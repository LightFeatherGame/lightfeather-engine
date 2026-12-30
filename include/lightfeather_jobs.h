#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace lightfeather {

struct JobSystemConfig {
    // 0 selects an automatic worker count (hardware threads minus the caller,
    // capped at kMaxAutoWorkerCount). The caller always participates in work.
    unsigned workerCount = 0;
    // 0 means no backpressure limit. When non-zero, Submit() and SubmitAfter()
    // reject new work once this many accepted jobs are unfinished, including
    // continuations that are still waiting for their dependencies.
    size_t maxQueuedJobs = 0;
};

enum class ShutdownMode {
    Drain,         // finish every accepted job before returning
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

    [[nodiscard]] bool IsValid() const noexcept { return m_state != nullptr; }
    [[nodiscard]] bool IsDone() const noexcept;
    [[nodiscard]] bool IsCancelled() const noexcept;
    [[nodiscard]] uint64_t Id() const noexcept;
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
    [[nodiscard]] JobHandle Submit(std::function<void()> task);

    template <typename Fn>
    [[nodiscard]] JobHandle Submit(Fn&& task) {
        using Task = std::decay_t<Fn>;
        return Submit(std::function<void()>(Task(std::forward<Fn>(task))));
    }

    // Schedules a callable to run after dependency completes. If dependency is
    // invalid or already done successfully, behaves like Submit(). If dependency
    // completed with an error or was cancelled, the returned handle completes with
    // the same error/cancellation without running task. Dependency must belong to
    // this system (foreign ownership returns an invalid handle). Waiting
    // continuations count toward PendingJobs() and maxQueuedJobs.
    [[nodiscard]] JobHandle SubmitAfter(const JobHandle& dependency, std::function<void()> task);

    template <typename Fn>
    [[nodiscard]] JobHandle SubmitAfter(const JobHandle& dependency, Fn&& task) {
        using Task = std::decay_t<Fn>;
        return SubmitAfter(dependency, std::function<void()>(Task(std::forward<Fn>(task))));
    }

    // Multi-dependency form: runs task once every dependency completed
    // successfully. Invalid handles are treated as already completed. If any
    // dependency fails or is cancelled, the returned handle completes with that
    // error/cancellation and task does not run; remaining dependencies are not
    // awaited. All valid dependencies must belong to this system.
    [[nodiscard]] JobHandle SubmitAfter(const std::vector<JobHandle>& dependencies, std::function<void()> task);

    template <typename Fn>
    [[nodiscard]] JobHandle SubmitAfter(const std::vector<JobHandle>& dependencies, Fn&& task) {
        using Task = std::decay_t<Fn>;
        return SubmitAfter(dependencies, std::function<void()>(Task(std::forward<Fn>(task))));
    }

    [[nodiscard]] JobHandle SubmitAfter(std::initializer_list<JobHandle> dependencies, std::function<void()> task);

    template <typename Fn>
    [[nodiscard]] JobHandle SubmitAfter(std::initializer_list<JobHandle> dependencies, Fn&& task) {
        using Task = std::decay_t<Fn>;
        return SubmitAfter(std::vector<JobHandle>(dependencies),
                           std::function<void()>(Task(std::forward<Fn>(task))));
    }

    // Convenience no-op job that completes after all dependencies succeed.
    [[nodiscard]] JobHandle WhenAll(const std::vector<JobHandle>& dependencies);
    [[nodiscard]] JobHandle WhenAll(std::initializer_list<JobHandle> dependencies);

    // Blocks until the handle completes, helping execute queued jobs meanwhile.
    void Wait(const JobHandle& handle) const { handle.Wait(); }

    // Waits for all work that was accepted before the call, including waiting
    // continuations. Intended for a barrier without concurrent producers; new
    // submissions extend the wait.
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

    // Async variant of ParallelFor: schedules chunks on worker threads and
    // returns immediately; the caller does not execute callbacks (unless the
    // pool was created with no workers, in which case it is an inline fallback).
    // The returned handle completes when all chunks finish; the first callback
    // exception is rethrown by Wait(). After Shutdown, the handle completes with
    // JobCancelledError.
    template <typename Fn>
    [[nodiscard]] JobHandle ParallelForAsync(size_t count, size_t grain, Fn&& fn) {
        return ParallelForAsync(size_t{ 0 }, count, grain, std::forward<Fn>(fn));
    }

    template <typename Fn>
    [[nodiscard]] JobHandle ParallelForAsync(size_t begin, size_t end, size_t grain, Fn&& fn) {
        if (begin >= end) return JobHandle{};
        return ParallelForAsyncImpl(begin, end, grain, std::function<void(size_t, size_t)>(
            [fn = std::forward<Fn>(fn)](size_t first, size_t last) mutable {
                for (size_t i = first; i < last; ++i) fn(i);
            }));
    }

    // Stops accepting work. Drain is also used by the destructor. Calling this
    // from one of this pool's worker threads throws std::logic_error.
    void Shutdown(ShutdownMode mode = ShutdownMode::Drain);

    [[nodiscard]] unsigned WorkerCount() const noexcept;
    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] bool IsWorkerThread() const noexcept;

    // Approximate number of accepted, unfinished jobs (queued, running, or
    // continuations waiting for dependencies; useful for telemetry).
    [[nodiscard]] size_t PendingJobs() const noexcept;
    // True when there are no accepted, unfinished jobs.
    [[nodiscard]] bool IsIdle() const noexcept { return PendingJobs() == 0; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    void ParallelForImpl(size_t begin, size_t end, size_t grain,
                         std::function<void(size_t, size_t)> body);
    JobHandle ParallelForAsyncImpl(size_t begin, size_t end, size_t grain,
                                   std::function<void(size_t, size_t)> body);
    friend class JobHandle;
};

} // namespace lightfeather
