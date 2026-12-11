#include "ccs/app/job_manager.h"

#include <algorithm>
#include <string>
#include <utility>

namespace ccs::app {
namespace {

// Progress events are coalesced to at most one per this interval, unless the state
// changed or the phase changed, which always emits immediately.  The docs ask for
// roughly one event per 100-250 ms.
constexpr std::chrono::milliseconds kCoalesceInterval{150};

std::string make_job_id(std::uint64_t counter) {
  return "job-" + std::to_string(counter);
}

}  // namespace

const char* job_state_name(JobState state) noexcept {
  switch (state) {
    case JobState::kQueued:
      return "queued";
    case JobState::kRunning:
      return "running";
    case JobState::kCancelling:
      return "cancelling";
    case JobState::kSucceeded:
      return "succeeded";
    case JobState::kFailed:
      return "failed";
    case JobState::kPartial:
      return "partial";
    case JobState::kCancelled:
      return "cancelled";
  }
  return "failed";
}

bool job_state_is_terminal(JobState state) noexcept {
  return state == JobState::kSucceeded || state == JobState::kFailed ||
         state == JobState::kPartial || state == JobState::kCancelled;
}

JobManager::JobManager(JobManagerLimits limits) : limits_(limits) {
  if (limits_.max_concurrent_jobs == 0) {
    limits_.max_concurrent_jobs = 1;
  }
  // A fixed worker pool: the docs forbid growing threads without bound when a job
  // arrives faster than it can be done.
  workers_.reserve(limits_.max_concurrent_jobs);
  for (std::size_t i = 0; i < limits_.max_concurrent_jobs; ++i) {
    workers_.emplace_back([this]() { worker_loop(); });
  }
}

JobManager::~JobManager() { shutdown(); }

void JobManager::set_callback(JobStateCallback callback) {
  std::lock_guard<std::mutex> lock(mutex_);
  callback_ = std::move(callback);
}

core::Result<std::string> JobManager::submit(JobRequest request) {
  if (!request.body) {
    return core::Error::make(core::ErrorCode::kInvalidArgument, "任务缺少执行体。");
  }

  std::unique_lock<std::mutex> lock(mutex_);
  if (stopping_) {
    return core::Error::make(core::ErrorCode::kCancelled, "程序正在关闭，不再接受任务。",
                             {}, true);
  }
  if (queue_.size() >= limits_.max_queued_jobs) {
    // Explicit rejection beats an unbounded queue that eventually exhausts memory.
    //
    // The limit covers WAITING jobs only, which is what max_queued_jobs names.  Running
    // jobs are bounded separately by max_concurrent_jobs (the worker count), so a caller
    // is never rejected merely because the pool is busy.
    return core::Error::make(core::ErrorCode::kMemoryLimit,
                             "任务队列已满，请等待当前任务完成后再提交。",
                             "queued=" + std::to_string(queue_.size()) + "; limit=" +
                                 std::to_string(limits_.max_queued_jobs),
                             true);
  }

  auto entry = std::make_shared<Entry>();
  entry->job_id = make_job_id(++next_id_);
  entry->operation = request.operation;
  entry->estimated_memory_mb = std::max(0.0, request.estimated_memory_mb);
  entry->body = std::move(request.body);
  entry->snapshot.job_id = entry->job_id;
  entry->snapshot.operation = entry->operation;
  entry->snapshot.state = JobState::kQueued;
  entry->snapshot.estimated_memory_mb = entry->estimated_memory_mb;

  jobs_[entry->job_id] = entry;
  queue_.push_back(entry);

  // Emit the queued state so the UI shows the job immediately.
  //
  // The callback must be invoked WITHOUT the mutex, because a host callback may call back
  // into the manager (for example to read a snapshot) and would then deadlock.  A
  // `std::lock_guard` cannot express that: unlocking it by hand and letting its destructor
  // unlock again is undefined behaviour and could corrupt the mutex state -- which showed
  // up as a hang when a job was submitted and the callback was non-trivial.  A
  // `std::unique_lock` can be unlocked and re-locked legally, so that is what is used here.
  const JobStateCallback callback = callback_;
  const std::string job_id = entry->job_id;
  const JobSnapshot snapshot = entry->snapshot;
  const bool has_callback = static_cast<bool>(callback);
  wake_.notify_one();
  if (has_callback) {
    // unique_lock releases the mutex for the duration of the callback and re-acquires it.
    // Inverting the scopes is what makes the lock discipline explicit.
    lock.unlock();
    callback(snapshot);
    lock.lock();
  }
  return job_id;
}

bool JobManager::cancel(const std::string& job_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = jobs_.find(job_id);
  if (found == jobs_.end()) {
    return false;
  }
  const auto& entry = found->second;
  if (job_state_is_terminal(entry->snapshot.state)) {
    // Cancelling a finished job is a no-op, not an error: the caller cannot know the
    // race, and reporting failure would be noise.
    return false;
  }
  entry->cancel->request_cancel();
  if (entry->snapshot.state == JobState::kRunning) {
    // Cancelling is a REQUEST: the job keeps running until it observes the token.
    entry->snapshot.state = JobState::kCancelling;
  }
  return true;
}

std::optional<JobSnapshot> JobManager::get(const std::string& job_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = jobs_.find(job_id);
  if (found == jobs_.end()) {
    return std::nullopt;
  }
  return found->second->snapshot;
}

std::vector<JobSnapshot> JobManager::list() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<JobSnapshot> snapshots;
  snapshots.reserve(jobs_.size());
  for (const auto& [id, entry] : jobs_) {
    (void)id;
    snapshots.push_back(entry->snapshot);
  }
  return snapshots;
}

void JobManager::wait_until_idle() {
  std::unique_lock<std::mutex> lock(mutex_);
  idle_.wait(lock, [this]() {
    if (!queue_.empty() || running_count_ > 0) {
      return false;
    }
    for (const auto& [id, entry] : jobs_) {
      (void)id;
      if (!job_state_is_terminal(entry->snapshot.state)) {
        return false;
      }
    }
    return true;
  });
}

void JobManager::shutdown() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) {
      return;
    }
    stopping_ = true;
    // Ask everything still queued or running to stop.  A running job sees this at its
    // next poll point and returns CANCELLED through the normal path, so the terminal
    // state stays truthful.
    for (auto& [id, entry] : jobs_) {
      (void)id;
      if (!job_state_is_terminal(entry->snapshot.state)) {
        entry->cancel->request_cancel();
      }
    }
  }
  wake_.notify_all();
  for (std::thread& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
  workers_.clear();
}

double JobManager::in_flight_memory() const {
  double total = 0.0;
  for (const auto& entry : queue_) {
    (void)entry;
  }
  for (const auto& [id, entry] : jobs_) {
    (void)id;
    if (entry->snapshot.state == JobState::kRunning ||
        entry->snapshot.state == JobState::kCancelling) {
      total += entry->estimated_memory_mb;
    }
  }
  return total;
}

std::shared_ptr<JobManager::Entry> JobManager::find_locked(const std::string& job_id) const {
  const auto found = jobs_.find(job_id);
  return found == jobs_.end() ? nullptr : found->second;
}

void JobManager::worker_loop() {
  for (;;) {
    std::shared_ptr<Entry> entry;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      wake_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
      if (stopping_ && queue_.empty()) {
        return;
      }
      if (queue_.empty()) {
        continue;
      }

      // Respect the memory budget: pick the first job that fits rather than always the
      // head, so one large job cannot block a stream of small ones indefinitely.  If
      // nothing fits and nothing is running, take the head anyway so a single oversized
      // job still makes progress instead of deadlocking the queue.
      std::size_t chosen = queue_.size();
      const double in_flight = in_flight_memory();
      for (std::size_t i = 0; i < queue_.size(); ++i) {
        if (running_count_ == 0 ||
            in_flight + queue_[i]->estimated_memory_mb <= limits_.max_in_flight_memory_mb) {
          chosen = i;
          break;
        }
      }
      if (chosen == queue_.size()) {
        chosen = 0;
      }

      entry = queue_[chosen];
      queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(chosen));
      entry->started = true;
      entry->snapshot.state = JobState::kRunning;
      ++running_count_;
    }

    run_job(entry);

    {
      std::lock_guard<std::mutex> lock(mutex_);
      --running_count_;
      idle_.notify_all();
    }
  }
}

void JobManager::run_job(const std::shared_ptr<Entry>& entry) {
  emit(entry, true);

  JobProgress progress;
  progress.state = JobState::kRunning;
  progress.phase = "";

  JobOutcome outcome;
  try {
    outcome = entry->body(progress, *entry->cancel);
  } catch (const std::bad_alloc&) {
    outcome.state = JobState::kFailed;
    outcome.error = core::Error::make(core::ErrorCode::kMemoryLimit,
                                      "内存不足，任务已中止。", {}, true);
  } catch (const std::exception& error) {
    outcome.state = JobState::kFailed;
    outcome.error = core::Error::make(core::ErrorCode::kInternalError,
                                      std::string("任务异常：") + error.what());
  } catch (...) {
    outcome.state = JobState::kFailed;
    outcome.error = core::Error::make(core::ErrorCode::kInternalError, "任务发生未知异常。");
  }

  // A body that returned Succeeded after the token was pulled is reported honestly as
  // cancelled ONLY if it produced nothing.  If it already committed output, the true
  // result is success -- reporting "cancelled" over written files is exactly the
  // dishonesty the docs prohibit.
  if (outcome.state == JobState::kSucceeded && entry->cancel->is_cancelled() &&
      outcome.produced_paths.empty()) {
    outcome.state = JobState::kCancelled;
    outcome.error = core::Error::make(core::ErrorCode::kCancelled, "任务已取消。");
  }
  if (outcome.state == JobState::kFailed &&
      outcome.error.code == core::ErrorCode::kCancelled) {
    outcome.state = JobState::kCancelled;
  }
  if (outcome.state == JobState::kRunning || outcome.state == JobState::kQueued) {
    // A body that never set a terminal state is a bug; do not invent success.
    outcome.state = JobState::kFailed;
    outcome.error = core::Error::make(core::ErrorCode::kInternalError,
                                      "任务未返回终态。");
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    entry->snapshot.state = outcome.state;
    entry->snapshot.outcome = outcome;
    entry->snapshot.phase = "";
  }
  emit(entry, true);
}

void JobManager::emit(const std::shared_ptr<Entry>& entry, bool force) {
  JobStateCallback callback;
  JobSnapshot snapshot;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    const bool state_changed = entry->snapshot.state != entry->last_emitted_state;
    const bool phase_changed = entry->snapshot.phase != entry->last_emitted_phase;
    const bool terminal = job_state_is_terminal(entry->snapshot.state);
    const bool due = now - entry->last_emit >= kCoalesceInterval;

    // Terminal states and state/phase changes always go out; only bare progress ticks are
    // rate limited.
    if (!force && !terminal && !state_changed && !phase_changed && !due) {
      return;
    }

    entry->last_emit = now;
    entry->last_emitted_state = entry->snapshot.state;
    entry->last_emitted_phase = entry->snapshot.phase;
    entry->snapshot.sequence += 1;
    snapshot = entry->snapshot;
    callback = callback_;
  }
  if (callback) {
    callback(snapshot);
  }
}

}  // namespace ccs::app
