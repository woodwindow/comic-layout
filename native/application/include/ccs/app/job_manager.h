// Job manager: bounded queue, cancellation, progress coalescing.
//
// The rules from 02-系统架构与模块边界.md §6 that shape this design:
//
//   * thread count, queue depth and in-flight memory are BOUNDED.  A job that would
//     exceed the budget stays queued rather than allocating until the process dies.
//   * cancel is a REQUEST, not an immediate state flip.  A job that has already
//     committed its output reports the true success state; it must never report
//     "cancelled" and then continue writing into the output directory.
//   * progress is COALESCED to roughly one event per 100-250 ms.  Emitting per pixel or
//     per file floods the WebView2 message pipe and starves the UI.
//   * the terminal state reported by an event always matches what a later query returns.
#ifndef CCS_APP_JOB_MANAGER_H_
#define CCS_APP_JOB_MANAGER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ccs/core/result.h"

namespace ccs::app {

enum class JobState : std::uint8_t {
  kQueued,
  kRunning,
  kCancelling,
  kSucceeded,
  kFailed,
  kPartial,
  kCancelled,
};

[[nodiscard]] const char* job_state_name(JobState state) noexcept;
[[nodiscard]] bool job_state_is_terminal(JobState state) noexcept;

// Cooperative cancellation.  Operations poll `is_cancelled()` at safe points and return
// a CANCELLED error; nothing here kills a thread, because a killed thread could leave a
// staging directory half-written.
class CancelToken {
 public:
  CancelToken() = default;

  void request_cancel() { cancelled_.store(true, std::memory_order_release); }
  [[nodiscard]] bool is_cancelled() const noexcept {
    return cancelled_.load(std::memory_order_acquire);
  }

 private:
  std::atomic<bool> cancelled_{false};
};

// Progress report from an operation.
struct JobProgress {
  JobState state = JobState::kRunning;
  std::string phase;
  std::int64_t completed = 0;
  // -1 means unknown.  The wire format sends null, and the UI must not treat it as 0 or
  // as completion.
  std::int64_t total = -1;
  std::string detail;
};

// Per-item result for operations that act on a list (tidy, batch, split, copy).
//
// The docs require a "partial" state to be explainable: it is not enough to say a job
// partly succeeded without saying which items did. Before this existed, the page could only
// report "some files failed" with no list, so per-item failure was effectively invisible.
struct JobItemResult {
  std::string source;
  std::string destination;
  // "done" | "skipped" | "failed" | "notAttempted" | "blocked"
  std::string state;
  std::string message;
};

// What a job produced.
struct JobOutcome {
  JobState state = JobState::kSucceeded;
  std::string artifact_set_id;
  std::vector<std::string> produced_paths;
  std::vector<std::string> warnings;
  std::vector<JobItemResult> items;
  core::Error error;
};

struct JobSnapshot {
  std::string job_id;
  std::string operation;
  JobState state = JobState::kQueued;
  std::string phase;
  std::int64_t completed = 0;
  std::int64_t total = -1;
  std::uint64_t sequence = 0;
  double estimated_memory_mb = 0.0;
  JobOutcome outcome;
};

// The body of a job.  Runs on a worker thread.
//
// `progress` may be called often; the manager coalesces it.  `cancel` must be polled.
using JobBody = std::function<JobOutcome(JobProgress& progress, const CancelToken& cancel)>;

struct JobRequest {
  std::string operation;
  // Rough peak-memory estimate so the queue can respect the memory budget.  The docs
  // require a figure per job rather than an unbounded thread pool.
  double estimated_memory_mb = 0.0;
  JobBody body;
};

struct JobManagerLimits {
  std::size_t max_concurrent_jobs = 2;
  std::size_t max_queued_jobs = 32;
  // Jobs whose combined estimate exceeds this wait in the queue.
  double max_in_flight_memory_mb = 2048.0;
};

// Receives state changes.  Called on a worker thread; the host marshals to the UI thread.
using JobStateCallback = std::function<void(const JobSnapshot&)>;

class JobManager {
 public:
  explicit JobManager(JobManagerLimits limits = {});
  ~JobManager();

  JobManager(const JobManager&) = delete;
  JobManager& operator=(const JobManager&) = delete;

  void set_callback(JobStateCallback callback);

  // Enqueue a job.  Returns the job id, or an error when the queue is full: the docs
  // require an explicit rejection rather than unbounded growth.
  [[nodiscard]] core::Result<std::string> submit(JobRequest request);

  // Request cancellation.  Returns false when the job is unknown or already terminal.
  [[nodiscard]] bool cancel(const std::string& job_id);

  [[nodiscard]] std::optional<JobSnapshot> get(const std::string& job_id) const;
  [[nodiscard]] std::vector<JobSnapshot> list() const;

  // Block until every job reaches a terminal state.  Used by tests and by shutdown.
  void wait_until_idle();

  // Stop accepting jobs, request cancellation of everything running, and join.
  void shutdown();

 private:
  struct Entry {
    std::string job_id;
    std::string operation;
    double estimated_memory_mb = 0.0;
    JobBody body;
    std::shared_ptr<CancelToken> cancel = std::make_shared<CancelToken>();

    JobSnapshot snapshot;
    // Last emitted state, so a coalesced update does not repeat itself.
    JobState last_emitted_state = JobState::kQueued;
    std::string last_emitted_phase;
    std::chrono::steady_clock::time_point last_emit{};
    bool started = false;
  };

  void worker_loop();
  void run_job(const std::shared_ptr<Entry>& entry);
  void emit(const std::shared_ptr<Entry>& entry, bool force);
  [[nodiscard]] double in_flight_memory() const;
  [[nodiscard]] std::shared_ptr<Entry> find_locked(const std::string& job_id) const;

  JobManagerLimits limits_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::condition_variable idle_;
  std::deque<std::shared_ptr<Entry>> queue_;
  std::map<std::string, std::shared_ptr<Entry>> jobs_;
  std::vector<std::thread> workers_;
  JobStateCallback callback_;
  std::uint64_t next_id_ = 0;
  std::size_t running_count_ = 0;
  bool stopping_ = false;
};

}  // namespace ccs::app

#endif  // CCS_APP_JOB_MANAGER_H_
