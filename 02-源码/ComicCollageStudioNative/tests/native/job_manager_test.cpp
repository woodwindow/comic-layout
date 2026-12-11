// Job manager: bounded queue, cancellation semantics, progress coalescing.
//
// These tests use REAL threads and real timing.  The behaviours being verified --
// "cancel is a request, not a flip", "a committed job reports success even if cancel
// arrived", "progress is coalesced" -- cannot be checked with a mock, because they are
// statements about what actually happens under concurrency.
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "ccs/app/job_manager.h"
#include "test.h"

using ccs::app::CancelToken;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;
using ccs::app::JobProgress;
using ccs::app::JobOutcome;
using ccs::app::JobState;
using ccs::app::job_state_is_terminal;
using ccs::app::job_state_name;

namespace {

// Wait until `predicate` is true or the deadline passes.
template <typename Predicate>
bool wait_for(Predicate predicate, int timeout_ms = 5000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

JobOutcome succeed(std::vector<std::string> paths = {}) {
  JobOutcome outcome;
  outcome.state = JobState::kSucceeded;
  outcome.produced_paths = std::move(paths);
  return outcome;
}

}  // namespace

TEST_CASE("job states have the documented wire names") {
  CHECK_EQ(std::string(job_state_name(JobState::kQueued)), std::string("queued"));
  CHECK_EQ(std::string(job_state_name(JobState::kRunning)), std::string("running"));
  CHECK_EQ(std::string(job_state_name(JobState::kCancelling)), std::string("cancelling"));
  CHECK_EQ(std::string(job_state_name(JobState::kSucceeded)), std::string("succeeded"));
  CHECK_EQ(std::string(job_state_name(JobState::kFailed)), std::string("failed"));
  CHECK_EQ(std::string(job_state_name(JobState::kPartial)), std::string("partial"));
  CHECK_EQ(std::string(job_state_name(JobState::kCancelled)), std::string("cancelled"));
}

TEST_CASE("cancelling is not a terminal state") {
  // A cancelling job is still running; treating it as finished would let the UI show a
  // result that has not been produced.
  CHECK(!job_state_is_terminal(JobState::kCancelling));
  CHECK(!job_state_is_terminal(JobState::kRunning));
  CHECK(!job_state_is_terminal(JobState::kQueued));
  CHECK(job_state_is_terminal(JobState::kSucceeded));
  CHECK(job_state_is_terminal(JobState::kFailed));
  CHECK(job_state_is_terminal(JobState::kPartial));
  CHECK(job_state_is_terminal(JobState::kCancelled));
}

TEST_CASE("a successful job reaches a terminal success state") {
  JobManager manager;
  std::atomic<int> completions{0};
  manager.set_callback([&](const ccs::app::JobSnapshot& snapshot) {
    if (job_state_is_terminal(snapshot.state)) {
      ++completions;
    }
  });

  const auto id = manager.submit({"exportCollage", 100.0,
                                 [](JobProgress& progress, const CancelToken&) {
                                   progress.phase = "rendering";
                                   progress.completed = 1;
                                   progress.total = 2;
                                   return succeed({"a.png"});
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();

  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kSucceeded);
    CHECK_EQ(snapshot->outcome.produced_paths.size(), std::size_t{1});
  }
  CHECK(completions.load() >= 1);
}

TEST_CASE("a failing job reports failure with its error code") {
  JobManager manager;
  const auto id = manager.submit({"splitImages", 10.0,
                                 [](JobProgress&, const CancelToken&) {
                                   JobOutcome outcome;
                                   outcome.state = JobState::kFailed;
                                   outcome.error = ccs::core::Error::make(
                                       ccs::core::ErrorCode::kUnsupportedFormat, "无法解码。");
                                   return outcome;
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();
  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kFailed);
    CHECK(snapshot->outcome.error.code == ccs::core::ErrorCode::kUnsupportedFormat);
  }
}

TEST_CASE("cancel is a request that a cooperative job observes") {
  JobManager manager;
  const auto id = manager.submit({"longTask", 10.0,
                                 [](JobProgress& progress, const CancelToken& cancel) {
                                   for (int i = 0; i < 500; ++i) {
                                     if (cancel.is_cancelled()) {
                                       JobOutcome outcome;
                                       outcome.state = JobState::kCancelled;
                                       outcome.error = ccs::core::Error::make(
                                           ccs::core::ErrorCode::kCancelled, "已取消。");
                                       return outcome;
                                     }
                                     progress.completed = i;
                                     progress.total = 500;
                                     std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                   }
                                   return succeed();
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }

  // Let it start, then cancel.
  CHECK(wait_for([&]() {
    const auto snapshot = manager.get(*id);
    return snapshot.has_value() && snapshot->state == JobState::kRunning;
  }));

  CHECK(manager.cancel(*id));
  manager.wait_until_idle();

  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kCancelled);
  }
}

TEST_CASE("a job that already produced output reports success even if cancel arrived") {
  // This is the honesty rule from the docs: a cancel that lands after the output is
  // committed must NOT be reported as "cancelled", because files exist on disk.
  JobManager manager;
  std::atomic<bool> cancel_arrived{false};
  const auto id = manager.submit({"commitThenCancel", 10.0,
                                 [&](JobProgress&, const CancelToken& cancel) {
                                   // Simulate work that finishes and commits, and only then
                                   // notices the cancel request.
                                   std::this_thread::sleep_for(std::chrono::milliseconds(80));
                                   cancel_arrived.store(cancel.is_cancelled());
                                   return succeed({"committed.png"});
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  // Ask to cancel almost immediately; the job will observe it after committing.
  manager.cancel(*id);
  manager.wait_until_idle();

  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    // The job produced a file, so the truthful state is success.
    CHECK(snapshot->outcome.produced_paths.size() == 1);
    CHECK(snapshot->state == JobState::kSucceeded);
  }
  CHECK(cancel_arrived.load());
}

TEST_CASE("a body returning a non-terminal state is reported as a failure") {
  // A body that forgets to set a terminal state is a bug; inventing success would hide it.
  JobManager manager;
  const auto id = manager.submit({"buggy", 1.0,
                                 [](JobProgress&, const CancelToken&) {
                                   JobOutcome outcome;
                                   outcome.state = JobState::kRunning;
                                   return outcome;
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();
  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kFailed);
    CHECK(snapshot->outcome.error.code == ccs::core::ErrorCode::kInternalError);
  }
}

TEST_CASE("a throwing body is caught and reported, never propagated") {
  JobManager manager;
  const auto id = manager.submit({"throws", 1.0,
                                 [](JobProgress&, const CancelToken&) -> JobOutcome {
                                   throw std::runtime_error("boom");
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();
  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    CHECK(snapshot->state == JobState::kFailed);
  }
}

TEST_CASE("the queue is bounded and rejects overflow explicitly") {
  JobManagerLimits limits;
  limits.max_concurrent_jobs = 1;
  limits.max_queued_jobs = 2;
  JobManager manager(limits);

  std::atomic<bool> release{false};
  std::atomic<int> started{0};
  auto blocking_body = [&](JobProgress&, const CancelToken&) {
    ++started;
    while (!release.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return succeed();
  };

  // One job moves out of the queue into a worker; two more fill the waiting slots.
  const auto first = manager.submit({"block", 1.0, blocking_body});
  CHECK(first.ok());
  CHECK(wait_for([&]() { return started.load() == 1; }));

  const auto second = manager.submit({"queued1", 1.0, blocking_body});
  const auto third = manager.submit({"queued2", 1.0, blocking_body});
  CHECK(second.ok());
  CHECK(third.ok());

  // The next submission must be refused rather than growing without bound.
  const auto overflow = manager.submit({"overflow", 1.0, blocking_body});
  CHECK(!overflow.ok());
  if (!overflow.ok()) {
    CHECK(overflow.error().code == ccs::core::ErrorCode::kMemoryLimit);
    CHECK(overflow.error().retryable);
  }

  release.store(true);
  manager.shutdown();
}

TEST_CASE("concurrency is bounded by max_concurrent_jobs") {
  JobManagerLimits limits;
  limits.max_concurrent_jobs = 2;
  limits.max_queued_jobs = 16;
  JobManager manager(limits);

  std::atomic<int> concurrent{0};
  std::atomic<int> peak{0};
  auto body = [&](JobProgress&, const CancelToken&) {
    const int now = ++concurrent;
    int expected = peak.load();
    while (now > expected && !peak.compare_exchange_weak(expected, now)) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    --concurrent;
    return succeed();
  };

  for (int i = 0; i < 6; ++i) {
    CHECK(manager.submit({"job" + std::to_string(i), 1.0, body}).ok());
  }
  manager.wait_until_idle();
  // Never more than the configured worker count runs at once.
  CHECK(peak.load() <= 2);
  CHECK(peak.load() >= 1);
}

TEST_CASE("progress events are coalesced rather than emitted per tick") {
  // A job that ticks 400 times quickly must not produce 400 events; the UI would be
  // flooded and the WebView2 message pipe starved.
  JobManager manager;
  std::atomic<int> progress_events{0};
  manager.set_callback([&](const ccs::app::JobSnapshot& snapshot) {
    if (snapshot.state == JobState::kRunning) {
      ++progress_events;
    }
  });

  const auto id = manager.submit({"chatty", 1.0,
                                 [](JobProgress& progress, const CancelToken&) {
                                   progress.total = 400;
                                   for (int i = 0; i < 400; ++i) {
                                     progress.completed = i;
                                     std::this_thread::sleep_for(std::chrono::microseconds(200));
                                   }
                                   return succeed();
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();
  // 400 ticks in ~80 ms cannot produce anything close to 400 events at a 150 ms cadence.
  CHECK(progress_events.load() < 20);
  CHECK(progress_events.load() >= 1);
}

TEST_CASE("an unknown total is preserved as -1 rather than zero") {
  JobManager manager;
  const auto id = manager.submit({"unknownTotal", 1.0,
                                 [](JobProgress& progress, const CancelToken&) {
                                   // Never set total: the UI must render indeterminate.
                                   progress.completed = 3;
                                   return succeed();
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();
  const auto snapshot = manager.get(*id);
  CHECK(snapshot.has_value());
  if (snapshot.has_value()) {
    // A job that never declared a total keeps -1, which the host serialises as null.
    CHECK_EQ(snapshot->total, std::int64_t{-1});
  }
}

TEST_CASE("every event carries a monotonically increasing sequence per job") {
  JobManager manager;
  std::vector<std::uint64_t> sequences;
  std::mutex sequences_mutex;
  manager.set_callback([&](const ccs::app::JobSnapshot& snapshot) {
    std::lock_guard<std::mutex> lock(sequences_mutex);
    sequences.push_back(snapshot.sequence);
  });

  const auto id = manager.submit({"sequenced", 1.0,
                                 [](JobProgress& progress, const CancelToken&) {
                                   for (int i = 0; i < 5; ++i) {
                                     progress.phase = "phase" + std::to_string(i);
                                     progress.completed = i;
                                     progress.total = 5;
                                   }
                                   return succeed();
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();

  bool increasing = true;
  for (std::size_t i = 1; i < sequences.size(); ++i) {
    if (sequences[i] <= sequences[i - 1]) {
      increasing = false;
    }
  }
  CHECK(increasing);
  CHECK(sequences.size() >= 2);
}

TEST_CASE("cancel of an unknown or finished job is a harmless false") {
  JobManager manager;
  CHECK(!manager.cancel("job-does-not-exist"));
  const auto id = manager.submit({"quick", 1.0, [](JobProgress&, const CancelToken&) {
                                   return succeed();
                                 }});
  CHECK(id.ok());
  if (!id.ok()) {
    return;
  }
  manager.wait_until_idle();
  CHECK(!manager.cancel(*id));
}

TEST_CASE("submitting after shutdown is refused") {
  JobManager manager;
  manager.shutdown();
  const auto id = manager.submit({"late", 1.0, [](JobProgress&, const CancelToken&) {
                                   return succeed();
                                 }});
  CHECK(!id.ok());
  if (!id.ok()) {
    CHECK(id.error().code == ccs::core::ErrorCode::kCancelled);
  }
}

CCS_TEST_MAIN()
