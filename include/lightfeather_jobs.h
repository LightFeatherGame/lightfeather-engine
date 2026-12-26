#pragma once
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace lightfeather {

struct JobSystemConfig {
    // 0 selects an automatic worker count (hardware threads minus the caller,
    // capped at kMaxAutoWorkerCount). The caller always participates in work.
    unsigned workerCount = 0;
    // 0 means no backpressure limit. When non-zero, Submit() returns an invalid
    // handle once this many submitted jobs are queued or running.
    size_t maxQueuedJobs = 0;
};

enum class ShutdownMode {
    Drain,         // finish every queued job before returning
    CancelPending  // skip queued jobs, wait for running jobs, cancel their handles
};

class JobCancelledError final : public std::runtime_error {
public:
    JobCancelledError() : std::runtime_error("LightFeather job was cancelled") {}
};

namespace detail {
struct JobState;
struct JobHandleAccess;
}

// Copyable completion handle. Waiting rethrows an exception raised by the job
// or throws JobCancelledError if Shutdown(CancelPending) skipped the job.
// A handle must not outlive its JobSystem while the job is still incomplete.
class JobHandle {
public:
    JobHandle() = default;

    bool IsValid() const noexcept { return m_state != nullptr; }
    bool IsDone() const noexcept;
    bool IsCancelled() const noexcept;
    uint64_t Id() const noexcept;
    void Wait() const;
    void Reset() noexcept { m_state.reset(); }

private:
    explicit JobHandle(std::shared_ptr<detail::JobState> state)
        : m_state(std::move(state)) {}

    std::shared_ptr<detail::JobState> m_state;
    friend struct detail::JobHandleAccess;
};

// Fixed-size worker pool with per-worker work-stealing queues.
// Submit() is thread-safe. Jobs may submit, wait for and parallel-for more jobs:
// a blocked caller helps execute queued work, so nested waits cannot starve the
// pool. Callbacks run concurrently and must synchronize data they share.
// Shutdown and destruction must be invoked from outside a worker thread.
class JobSystem {
public:
    static constexpr unsigned kMaxAutoWorkerCount = 15;

    explicit JobSystem(const JobSystemConfig& config = JobSystemConfig{});
    ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    // Schedules a callable and returns immediately. An empty callable or a call
    // made after shutdown/while the submission limit is reached returns an
    // invalid handle. Exceptions are captured and rethrown by Wait().
    JobHandle Submit(std::function<void()> task);

    template <typename Fn>
    JobHandle Submit(Fn&& task) {
        using Task = std::decay_t<Fn>;
        return Submit(std::function<void()>(Task(std::forward<Fn>(task))));
    }

    // Blocks until the handle completes, helping execute queued jobs meanwhile.
    void Wait(const JobHandle& handle) const { handle.Wait(); }

    // Waits for all work that is currently queued or running. Intended for a
    // barrier without concurrent producers; new submissions extend the wait.
    void WaitIdle() const;

    // Runs fn(index) for every index in [0, count), or [begin, end).
    // grain is the smallest unit handed to one task; tasks are also balanced
    // across workers regardless of grain. The caller participates in execution.
    // The first callback exception is rethrown after all spawned chunks finish.
    // After Shutdown, ParallelFor throws JobCancelledError instead of running.
    template <typename Fn>
    void ParallelFor(size_t count, size_t grain, Fn&& fn) {
        ParallelFor(size_t{ 0 }, count, grain, std::forward<Fn>(fn));
    }

    template <typename Fn>
    void ParallelFor(size_t begin, size_t end, size_t grain, Fn&& fn) {
        if (begin >= end) return;
        ParallelForImpl(begin, end, grain, std::function<void(size_t, size_t)>(
            [fn = std::forward<Fn>(fn)](size_t first, size_t last) mutable {
                for (size_t i = first; i < last; ++i) fn(i);
            }));
    }

    // Stops accepting work. Drain is also used by the destructor. Calling this
    // from one of this pool's worker threads throws std::logic_error.
    void Shutdown(ShutdownMode mode = ShutdownMode::Drain);

    unsigned WorkerCount() const noexcept;
    bool IsRunning() const noexcept;
    bool IsWorkerThread() const noexcept;

    // Approximate number of queued plus running jobs (useful for telemetry).
    size_t PendingJobs() const noexcept;
    // True when there are no queued or running jobs.
    bool IsIdle() const noexcept { return PendingJobs() == 0; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    void ParallelForImpl(size_t begin, size_t end, size_t grain,
                         std::function<void(size_t, size_t)> body);
    friend class JobHandle;
};

} // namespace lightfeather
