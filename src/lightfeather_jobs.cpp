#include "lightfeather_jobs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

namespace lightfeather {
namespace detail {

struct JobState {
    uint64_t id = 0;
    JobSystem* owner = nullptr;
    std::atomic<bool> done{ false };
    std::atomic<bool> cancelled{ false };
    std::exception_ptr error;
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::function<void(const std::exception_ptr&)>> continuations;
};

struct JobHandleAccess {
    static JobHandle Make(std::shared_ptr<JobState> state) {
        return JobHandle(std::move(state));
    }
    static std::shared_ptr<JobState> Get(const JobHandle& handle) {
        return handle.m_state;
    }
};

} // namespace detail

namespace {

constexpr unsigned kMaxConfiguredWorkerCount = 256;
constexpr unsigned kInvalidWorkerIndex = std::numeric_limits<unsigned>::max();
constexpr size_t kChunksPerParallelism = 4;
constexpr auto kWaitSlice = std::chrono::microseconds(250);

// Lifecycle phases. Active accepts public submissions; Draining finishes all
// accepted work (including continuations that are still waiting on their
// dependencies) and still accepts those internal continuations; CancelPending
// rejects new work and cancels queued/internal pending work.
constexpr unsigned kPhaseActive = 0;
constexpr unsigned kPhaseDraining = 1;
constexpr unsigned kPhaseCancelPending = 2;

thread_local const void* t_workerOwner = nullptr;
thread_local unsigned t_workerIndex = kInvalidWorkerIndex;
thread_local const void* t_runningOwner = nullptr;
thread_local unsigned t_runningIndex = 0;
thread_local unsigned t_runningDepth = 0;

struct CompletionWorkItem {
    std::function<void(const std::exception_ptr&)> continuation;
    std::exception_ptr error;
};

struct CompletionTrampoline {
    std::vector<CompletionWorkItem> queue;
};

// Continuations can complete other jobs (chains, cancellation propagation).
// Queueing nested completions here keeps stack depth constant for long chains.
thread_local CompletionTrampoline* t_completionTrampoline = nullptr;

unsigned ResolveWorkerCount(unsigned requested) {
    if (requested != 0) return std::min(requested, kMaxConfiguredWorkerCount);
    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned usable = hardware > 1 ? hardware - 1 : 0;
    return std::min(usable, JobSystem::kMaxAutoWorkerCount);
}

bool IsCancellationError(const std::exception_ptr& error) {
    if (!error) return false;
    try {
        std::rethrow_exception(error);
    } catch (const JobCancelledError&) {
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace

struct JobSystem::Impl {
    struct BatchState {
        std::shared_ptr<detail::JobState> completion;
        std::atomic<size_t> remaining{ 0 };
        std::atomic<bool> failed{ false };
        std::mutex errorMutex;
        std::exception_ptr firstError;
        std::function<void(size_t, size_t)> body;
    };

    struct TaskNode {
        std::function<void()> fn;
        std::shared_ptr<detail::JobState> state;
        std::shared_ptr<BatchState> batch; // non-null for internal ParallelFor chunks
        size_t first = 0;
        size_t last = 0;
    };

    struct JoinState {
        std::shared_ptr<detail::JobState> completion;
        std::function<void()> task;
        std::atomic<unsigned> outcome{ 0 }; // 0 pending, 1 enqueued, 2 failed
        std::atomic<size_t> remaining{ 0 };
    };

    struct Queue {
        std::mutex mutex;
        std::deque<TaskNode*> tasks;
    };

    explicit Impl(JobSystem* ownerSystem, const JobSystemConfig& config)
        : workerCount(ResolveWorkerCount(config.workerCount)),
          maxQueuedJobs(config.maxQueuedJobs) {
        owner = ownerSystem;
        queues.reserve(workerCount);
        for (unsigned i = 0; i < workerCount; ++i) {
            queues.push_back(std::make_unique<Queue>());
        }
        workers.reserve(workerCount);
        try {
            for (unsigned i = 0; i < workerCount; ++i) {
                workers.emplace_back([this, i]() { WorkerMain(i); });
            }
        } catch (...) {
            BeginStopping();
            JoinWorkers();
            queues.clear();
            throw;
        }
    }

    ~Impl() {
        Shutdown(ShutdownMode::Drain);
    }

    unsigned workerCount = 0;
    size_t maxQueuedJobs = 0;
    JobSystem* owner = nullptr;
    std::atomic<unsigned> phase{ kPhaseActive };
    std::atomic<size_t> pending{ 0 };
    std::atomic<unsigned> idleWorkers{ 0 };
    std::atomic<uint64_t> nextId{ 0 };
    std::atomic<unsigned> roundRobin{ 0 };
    // Submissions take shared locks so independent producer threads can enqueue
    // concurrently; Shutdown takes an exclusive lock to stop/cancel queues.
    mutable std::shared_mutex dispatchMutex;
    std::mutex waitMutex;
    std::condition_variable waitCv;
    std::vector<std::unique_ptr<Queue>> queues;
    std::vector<std::thread> workers;

    bool IsPermanentWorker() const noexcept {
        return t_workerOwner == this;
    }

    bool IsExecutingHere() const noexcept {
        return t_workerOwner == this || t_runningOwner == this;
    }

    unsigned LocalQueueIndex() const noexcept {
        if (t_workerOwner == this) return t_workerIndex;
        if (t_runningOwner == this) return t_runningIndex % std::max(1u, workerCount);
        return kInvalidWorkerIndex;
    }

    struct ExecutionScope {
        const void* previousOwner = nullptr;
        unsigned previousIndex = 0;
        unsigned previousDepth = 0;

        explicit ExecutionScope(Impl* impl) {
            previousOwner = t_runningOwner;
            previousIndex = t_runningIndex;
            previousDepth = t_runningDepth;

            t_runningOwner = impl;
            if (previousOwner == impl) {
                t_runningIndex = previousIndex;
                t_runningDepth = previousDepth + 1;
            } else {
                t_runningIndex = t_workerOwner == impl ? t_workerIndex : 0;
                t_runningDepth = 1;
            }
        }

        ~ExecutionScope() {
            t_runningOwner = previousOwner;
            t_runningIndex = previousIndex;
            t_runningDepth = previousDepth;
        }
    };

    unsigned CurrentDepth() const noexcept {
        return t_runningOwner == this ? t_runningDepth : 0;
    }

    std::shared_ptr<detail::JobState> MakeState() {
        auto state = std::make_shared<detail::JobState>();
        state->id = nextId.fetch_add(1, std::memory_order_relaxed) + 1;
        state->owner = this->owner;
        return state;
    }

    static void CompleteState(detail::JobState& state, std::exception_ptr error = {}) {
        std::vector<std::function<void(const std::exception_ptr&)>> continuations;
        std::exception_ptr effectiveError;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (state.done.load(std::memory_order_acquire)) return;
            if (error) state.error = std::move(error);
            if (state.error) {
                effectiveError = state.error;
            } else if (state.cancelled.load(std::memory_order_acquire)) {
                effectiveError = std::make_exception_ptr(JobCancelledError());
            }
            continuations.swap(state.continuations);
            state.done.store(true, std::memory_order_release);
        }
        state.cv.notify_all();
        if (continuations.empty()) return;

        if (CompletionTrampoline* trampoline = t_completionTrampoline) {
            for (auto& continuation : continuations) {
                try {
                    trampoline->queue.push_back(
                        CompletionWorkItem{ std::move(continuation), effectiveError });
                } catch (...) {
                    try {
                        continuation(effectiveError);
                    } catch (...) {
                        // Continuations are internal scheduling hooks; they must not throw.
                    }
                }
            }
            return;
        }

        CompletionTrampoline trampoline;
        t_completionTrampoline = &trampoline;
        for (auto& continuation : continuations) {
            try {
                trampoline.queue.push_back(
                    CompletionWorkItem{ std::move(continuation), effectiveError });
            } catch (...) {
                try {
                    continuation(effectiveError);
                } catch (...) {
                }
            }
        }
        for (size_t i = 0; i < trampoline.queue.size(); ++i) {
            CompletionWorkItem item = std::move(trampoline.queue[i]);
            try {
                item.continuation(item.error);
            } catch (...) {
                // Continuations are internal scheduling hooks; they must not throw.
            }
        }
        t_completionTrampoline = nullptr;
    }

    static void CompleteStateCancelled(detail::JobState& state) {
        state.cancelled.store(true, std::memory_order_release);
        CompleteState(state);
    }

    static void CompleteStateFromDependencyError(detail::JobState& state,
                                                 const std::exception_ptr& error) {
        if (IsCancellationError(error)) {
            CompleteStateCancelled(state);
        } else {
            CompleteState(state, error);
        }
    }

    void WakeOne() {
        // idleWorkers is incremented under waitMutex before the task check, so
        // seeing zero here means no worker is between check and wait.
        if (idleWorkers.load(std::memory_order_acquire) == 0) return;
        std::lock_guard<std::mutex> lock(waitMutex);
        waitCv.notify_one();
    }

    void WakeAll() {
        if (idleWorkers.load(std::memory_order_acquire) == 0) return;
        std::lock_guard<std::mutex> lock(waitMutex);
        waitCv.notify_all();
    }

    void FinishPending() {
        if (pending.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> lock(waitMutex);
            waitCv.notify_all();
        }
    }

    bool ReservePending() {
        if (maxQueuedJobs == 0) {
            pending.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        size_t current = pending.load(std::memory_order_relaxed);
        while (current < maxQueuedJobs) {
            if (pending.compare_exchange_weak(current, current + 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                return true;
            }
        }
        return false;
    }

    bool ReserveContinuationPending() {
        std::shared_lock<std::shared_mutex> dispatchLock(dispatchMutex);
        if (phase.load(std::memory_order_acquire) != kPhaseActive) return false;
        return ReservePending();
    }

    struct PendingGuard {
        Impl* impl = nullptr;

        explicit PendingGuard(Impl* target) : impl(target) {}
        PendingGuard(const PendingGuard&) = delete;
        PendingGuard& operator=(const PendingGuard&) = delete;
        ~PendingGuard() {
            if (impl) impl->FinishPending();
        }
        void Release() noexcept { impl = nullptr; }
    };

    unsigned SelectSubmitQueue() noexcept {
        const unsigned local = LocalQueueIndex();
        if (local != kInvalidWorkerIndex && local < workerCount) return local;
        return roundRobin.fetch_add(1, std::memory_order_relaxed) % workerCount;
    }

    // Requires dispatchMutex and at least one worker queue.
    void PushReserved(Queue& queue, TaskNode* node) {
        std::lock_guard<std::mutex> lock(queue.mutex);
        queue.tasks.push_back(node);
    }

    // Requires dispatchMutex and a pending reservation for node.
    void PushNodeReserved(std::function<void()> task, const std::shared_ptr<detail::JobState>& state) {
        auto node = std::make_unique<TaskNode>();
        node->fn = std::move(task);
        node->state = state;
        const unsigned queueIndex = SelectSubmitQueue();
        PushReserved(*queues[queueIndex], node.get());
        node.release();
    }

    bool HasAnyTask() {
        for (auto& queue : queues) {
            std::lock_guard<std::mutex> lock(queue->mutex);
            if (!queue->tasks.empty()) return true;
        }
        return false;
    }

    TaskNode* TryTakeTask() {
        if (queues.empty()) return nullptr;
        if (phase.load(std::memory_order_acquire) == kPhaseCancelPending) return nullptr;

        const unsigned count = static_cast<unsigned>(queues.size());
        const unsigned local = LocalQueueIndex();
        unsigned start = 0;
        if (local != kInvalidWorkerIndex && local < count) {
            {
                std::lock_guard<std::mutex> lock(queues[local]->mutex);
                if (!queues[local]->tasks.empty()) {
                    TaskNode* task = queues[local]->tasks.back();
                    queues[local]->tasks.pop_back();
                    return task;
                }
            }
            start = (local + 1) % count;
        } else {
            start = roundRobin.fetch_add(1, std::memory_order_relaxed) % count;
        }

        for (unsigned offset = 0; offset < count; ++offset) {
            Queue& queue = *queues[(start + offset) % count];
            std::lock_guard<std::mutex> lock(queue.mutex);
            if (!queue.tasks.empty()) {
                TaskNode* task = queue.tasks.front();
                queue.tasks.pop_front();
                return task;
            }
        }
        return nullptr;
    }

    static void StoreBatchError(BatchState& batch, std::exception_ptr error) {
        std::lock_guard<std::mutex> lock(batch.errorMutex);
        if (!batch.firstError) batch.firstError = std::move(error);
        batch.failed.store(true, std::memory_order_release);
    }

    static void CompleteBatch(BatchState& batch) {
        std::exception_ptr batchError;
        {
            std::lock_guard<std::mutex> lock(batch.errorMutex);
            batchError = batch.firstError;
        }
        const bool cancelled = IsCancellationError(batchError);
        if (cancelled) batch.completion->cancelled.store(true, std::memory_order_release);
        CompleteState(*batch.completion, cancelled ? std::exception_ptr{} : batchError);
    }

    static void CompleteBatchChunk(BatchState& batch, std::exception_ptr error = {}) {
        if (error) StoreBatchError(batch, std::move(error));
        if (batch.remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            CompleteBatch(batch);
        }
    }

    static void RunBatchChunk(BatchState& batch, size_t first, size_t last) {
        if (batch.body && !batch.failed.load(std::memory_order_acquire)) {
            try {
                batch.body(first, last);
            } catch (...) {
                StoreBatchError(batch, std::current_exception());
            }
        }
        CompleteBatchChunk(batch);
    }

    void ExecuteInline(std::function<void()> task, const std::shared_ptr<detail::JobState>& state) {
        std::exception_ptr error;
        try {
            task();
        } catch (...) {
            error = std::current_exception();
        }
        CompleteState(*state, std::move(error));
        FinishPending();
    }

    void RunNode(TaskNode* node) {
        std::shared_ptr<detail::JobState> state = std::move(node->state);
        std::shared_ptr<BatchState> batch = std::move(node->batch);
        const size_t first = node->first;
        const size_t last = node->last;
        std::exception_ptr error;
        {
            ExecutionScope scope(this);
            if (batch) {
                RunBatchChunk(*batch, first, last);
            } else {
                try {
                    node->fn();
                } catch (...) {
                    error = std::current_exception();
                }
            }
        }
        delete node;
        if (state) {
            CompleteState(*state, std::move(error));
        } else if (error && batch) {
            // ParallelFor chunks normally account for completion themselves.
            CompleteBatchChunk(*batch, std::move(error));
        }
        FinishPending();
    }

    bool TryRunOne() {
        TaskNode* task = TryTakeTask();
        if (!task) return false;
        RunNode(task);
        return true;
    }

    void WorkerMain(unsigned index) {
        t_workerOwner = this;
        t_workerIndex = index;
        for (;;) {
            if (TaskNode* task = TryTakeTask()) {
                RunNode(task);
                continue;
            }

            std::unique_lock<std::mutex> lock(waitMutex);
            idleWorkers.fetch_add(1, std::memory_order_release);
            if (HasAnyTask()) {
                idleWorkers.fetch_sub(1, std::memory_order_release);
                continue;
            }
            const unsigned currentPhase = phase.load(std::memory_order_acquire);
            if (currentPhase == kPhaseCancelPending ||
                (currentPhase == kPhaseDraining && pending.load(std::memory_order_acquire) == 0)) {
                idleWorkers.fetch_sub(1, std::memory_order_release);
                break;
            }
            waitCv.wait(lock);
            idleWorkers.fetch_sub(1, std::memory_order_release);
        }
        t_workerOwner = nullptr;
        t_workerIndex = kInvalidWorkerIndex;
    }

    void WaitForState(detail::JobState& state) {
        while (!state.done.load(std::memory_order_acquire)) {
            if (TryRunOne()) continue;
            std::unique_lock<std::mutex> lock(state.mutex);
            state.cv.wait_for(lock, kWaitSlice, [&state]() {
                return state.done.load(std::memory_order_acquire);
            });
        }
    }

    void WaitIdle() {
        const size_t baseline = CurrentDepth();
        while (pending.load(std::memory_order_acquire) > baseline) {
            if (TryRunOne()) continue;
            std::unique_lock<std::mutex> lock(waitMutex);
            waitCv.wait_for(lock, kWaitSlice, [this, baseline]() {
                return pending.load(std::memory_order_acquire) <= baseline;
            });
        }
    }

    void CancelNode(TaskNode* node) {
        std::shared_ptr<detail::JobState> state = std::move(node->state);
        std::shared_ptr<BatchState> batch = std::move(node->batch);
        delete node;
        if (state) {
            CompleteStateCancelled(*state);
        } else if (batch) {
            CompleteBatchChunk(*batch, std::make_exception_ptr(JobCancelledError()));
        }
        FinishPending();
    }

    void BeginStopping() {
        unsigned expected = kPhaseActive;
        phase.compare_exchange_strong(expected, kPhaseCancelPending,
                                      std::memory_order_acq_rel);
        WakeAll();
    }

    void JoinWorkers() {
        for (auto& worker : workers) {
            if (worker.joinable()) worker.join();
        }
        workers.clear();
    }

    // Public submission path: checks the active phase and reserves pending.
    bool EnqueueTask(std::function<void()> task, const std::shared_ptr<detail::JobState>& state) {
        if (!task || !state) return false;
        {
            std::shared_lock<std::shared_mutex> dispatchLock(dispatchMutex);
            if (phase.load(std::memory_order_acquire) != kPhaseActive) return false;
            if (!ReservePending()) return false;

            if (workerCount == 0) {
                dispatchLock.unlock();
                ExecuteInline(std::move(task), state);
                return true;
            }
            try {
                PushNodeReserved(std::move(task), state);
            } catch (...) {
                FinishPending();
                throw;
            }
        }
        WakeOne();
        return true;
    }

    // Internal continuation path: pending was already reserved when the
    // continuation was accepted. Allowed while draining as well as while active.
    // Returns false without touching the reservation when the pool is cancelling;
    // the caller must then cancel the handle and release pending. Returns true
    // when the reservation has been consumed (queued/executed, or failed and
    // completed with an exception).
    bool EnqueueReservedTask(std::function<void()> task,
                             const std::shared_ptr<detail::JobState>& state) {
        if (!task || !state) return false;
        std::shared_lock<std::shared_mutex> dispatchLock(dispatchMutex);
        if (phase.load(std::memory_order_acquire) == kPhaseCancelPending) return false;
        if (workerCount == 0) {
            dispatchLock.unlock();
            ExecuteInline(std::move(task), state);
            return true;
        }
        try {
            PushNodeReserved(std::move(task), state);
        } catch (...) {
            dispatchLock.unlock();
            CompleteState(*state, std::current_exception());
            FinishPending();
            return true;
        }
        dispatchLock.unlock();
        WakeOne();
        return true;
    }

    void Shutdown(ShutdownMode mode) {
        const unsigned target = (mode == ShutdownMode::Drain) ? kPhaseDraining
                                                              : kPhaseCancelPending;
        unsigned expected = kPhaseActive;
        if (!phase.compare_exchange_strong(expected, target, std::memory_order_acq_rel)) return;

        std::vector<TaskNode*> cancelled;
        {
            std::unique_lock<std::shared_mutex> dispatchLock(dispatchMutex);
            if (mode == ShutdownMode::CancelPending) {
                for (auto& queue : queues) {
                    std::lock_guard<std::mutex> queueLock(queue->mutex);
                    while (!queue->tasks.empty()) {
                        cancelled.push_back(queue->tasks.front());
                        queue->tasks.pop_front();
                    }
                }
            }
        }
        WakeAll();

        for (TaskNode* node : cancelled) CancelNode(node);
        JoinWorkers();
        // Queues intentionally stay allocated: external waiters may still be
        // inspecting them after Shutdown returns. They are destroyed with Impl.
    }
};

JobSystem::JobSystem(const JobSystemConfig& config) {
    try {
        m_impl = std::make_unique<Impl>(this, config);
    } catch (...) {
        m_impl.reset();
        throw;
    }
}

JobSystem::~JobSystem() {
    if (m_impl) {
        m_impl->Shutdown(ShutdownMode::Drain);
        m_impl.reset();
    }
}

JobHandle JobSystem::Submit(std::function<void()> task) {
    if (!task || !m_impl) return JobHandle{};
    std::shared_ptr<detail::JobState> state = m_impl->MakeState();
    if (!m_impl->EnqueueTask(std::move(task), state)) return JobHandle{};
    return detail::JobHandleAccess::Make(std::move(state));
}

JobHandle JobSystem::SubmitAfter(const JobHandle& dependency, std::function<void()> task) {
    if (!task || !m_impl) return JobHandle{};
    if (m_impl->phase.load(std::memory_order_acquire) != kPhaseActive) return JobHandle{};

    auto depState = detail::JobHandleAccess::Get(dependency);
    if (!depState) return Submit(std::move(task));
    if (depState->owner != this) return JobHandle{};

    Impl* impl = m_impl.get();
    auto contState = impl->MakeState();

    // Fast path: dependency already completed.
    bool depDone = false;
    bool depCancelled = false;
    std::exception_ptr depError;
    {
        std::lock_guard<std::mutex> lock(depState->mutex);
        depDone = depState->done.load(std::memory_order_acquire);
        if (depDone) {
            depCancelled = depState->cancelled.load(std::memory_order_acquire);
            depError = depState->error;
        }
    }
    if (depDone) {
        if (depCancelled) {
            Impl::CompleteStateCancelled(*contState);
            return detail::JobHandleAccess::Make(std::move(contState));
        }
        if (depError) {
            Impl::CompleteState(*contState, depError);
            return detail::JobHandleAccess::Make(std::move(contState));
        }
        if (!impl->EnqueueTask(std::move(task), contState)) return JobHandle{};
        return detail::JobHandleAccess::Make(std::move(contState));
    }

    // Reserve pending now so chains and waiting continuations respect
    // backpressure and Drain shutdown waits for them.
    if (!impl->ReserveContinuationPending()) return JobHandle{};
    Impl::PendingGuard reservation(impl);

    auto taskPtr = std::make_shared<std::function<void()>>(std::move(task));
    std::function<void(const std::exception_ptr&)> continuation =
        [impl, contState, taskPtr](const std::exception_ptr& error) {
            if (error) {
                Impl::CompleteStateFromDependencyError(*contState, error);
                impl->FinishPending();
                return;
            }
            if (!impl->EnqueueReservedTask(std::move(*taskPtr), contState)) {
                Impl::CompleteStateCancelled(*contState);
                impl->FinishPending();
            }
        };

    bool registered = false;
    {
        std::lock_guard<std::mutex> lock(depState->mutex);
        if (!depState->done.load(std::memory_order_acquire)) {
            depState->continuations.push_back(std::move(continuation));
            registered = true;
        } else {
            depCancelled = depState->cancelled.load(std::memory_order_acquire);
            depError = depState->error;
        }
    }

    if (!registered) {
        if (depCancelled) {
            Impl::CompleteStateCancelled(*contState);
            impl->FinishPending();
            reservation.Release();
            return detail::JobHandleAccess::Make(std::move(contState));
        }
        if (depError) {
            Impl::CompleteState(*contState, depError);
            impl->FinishPending();
            reservation.Release();
            return detail::JobHandleAccess::Make(std::move(contState));
        }
        if (!impl->EnqueueReservedTask(std::move(*taskPtr), contState)) {
            Impl::CompleteStateCancelled(*contState);
            impl->FinishPending();
        }
        reservation.Release();
        return detail::JobHandleAccess::Make(std::move(contState));
    }

    // Ownership of the pending reservation moved to the registered continuation.
    reservation.Release();
    return detail::JobHandleAccess::Make(std::move(contState));
}

JobHandle JobSystem::SubmitAfter(std::initializer_list<JobHandle> dependencies,
                                 std::function<void()> task) {
    return SubmitAfter(std::vector<JobHandle>(dependencies), std::move(task));
}

JobHandle JobSystem::SubmitAfter(const std::vector<JobHandle>& dependencies,
                                 std::function<void()> task) {
    if (!task || !m_impl) return JobHandle{};
    if (m_impl->phase.load(std::memory_order_acquire) != kPhaseActive) return JobHandle{};

    Impl* impl = m_impl.get();
    std::vector<std::shared_ptr<detail::JobState>> states;
    states.reserve(dependencies.size());
    for (const JobHandle& dependency : dependencies) {
        auto state = detail::JobHandleAccess::Get(dependency);
        if (!state) continue;
        if (state->owner != this) return JobHandle{};

        bool done = false;
        bool cancelled = false;
        std::exception_ptr error;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            done = state->done.load(std::memory_order_acquire);
            if (done) {
                cancelled = state->cancelled.load(std::memory_order_acquire);
                error = state->error;
            }
        }
        if (done) {
            if (cancelled) {
                auto failed = impl->MakeState();
                Impl::CompleteStateCancelled(*failed);
                return detail::JobHandleAccess::Make(std::move(failed));
            }
            if (error) {
                auto failed = impl->MakeState();
                Impl::CompleteState(*failed, error);
                return detail::JobHandleAccess::Make(std::move(failed));
            }
            continue;
        }
        states.push_back(std::move(state));
    }
    if (states.empty()) return Submit(std::move(task));

    if (!impl->ReserveContinuationPending()) return JobHandle{};
    Impl::PendingGuard reservation(impl);

    auto join = std::make_shared<Impl::JoinState>();
    join->completion = impl->MakeState();
    join->task = std::move(task);
    join->remaining.store(states.size(), std::memory_order_relaxed);

    std::function<void(const std::exception_ptr&)> onDependencyDone =
        [impl, join](const std::exception_ptr& error) {
            if (error) {
                unsigned expectedOutcome = 0;
                if (join->outcome.compare_exchange_strong(expectedOutcome, 2,
                                                          std::memory_order_acq_rel)) {
                    Impl::CompleteStateFromDependencyError(*join->completion, error);
                    impl->FinishPending();
                }
                return;
            }
            if (join->outcome.load(std::memory_order_acquire) != 0) return;
            if (join->remaining.fetch_sub(1, std::memory_order_acq_rel) != 1) return;

            unsigned expectedOutcome = 0;
            if (!join->outcome.compare_exchange_strong(expectedOutcome, 1,
                                                       std::memory_order_acq_rel)) {
                return;
            }
            if (!impl->EnqueueReservedTask(std::move(join->task), join->completion)) {
                Impl::CompleteStateCancelled(*join->completion);
                impl->FinishPending();
            }
        };

    try {
        for (const auto& state : states) {
            if (join->outcome.load(std::memory_order_acquire) != 0) break;

            bool done = false;
            bool cancelled = false;
            std::exception_ptr error;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                done = state->done.load(std::memory_order_acquire);
                if (!done) {
                    state->continuations.push_back(onDependencyDone);
                } else {
                    cancelled = state->cancelled.load(std::memory_order_acquire);
                    error = state->error;
                }
            }
            if (done) {
                if (cancelled) {
                    onDependencyDone(std::make_exception_ptr(JobCancelledError()));
                } else {
                    onDependencyDone(error);
                }
            }
        }
    } catch (...) {
        unsigned expectedOutcome = 0;
        const bool won = join->outcome.compare_exchange_strong(expectedOutcome, 2,
                                                               std::memory_order_acq_rel);
        // If another callback already settled the join, it consumed the pending
        // reservation; otherwise PendingGuard releases it while unwinding.
        if (!won) reservation.Release();
        throw;
    }

    // Ownership of the pending reservation moved to the join callback/task.
    reservation.Release();
    return detail::JobHandleAccess::Make(join->completion);
}

JobHandle JobSystem::WhenAll(const std::vector<JobHandle>& dependencies) {
    return SubmitAfter(dependencies, []() {});
}

JobHandle JobSystem::WhenAll(std::initializer_list<JobHandle> dependencies) {
    return SubmitAfter(std::vector<JobHandle>(dependencies), []() {});
}

void JobSystem::WaitIdle() const {
    if (m_impl) m_impl->WaitIdle();
}

void JobSystem::ParallelForImpl(size_t begin, size_t end, size_t grain,
                                std::function<void(size_t, size_t)> body) {
    if (begin >= end || !body) return;
    const size_t count = end - begin;
    grain = std::max<size_t>(1, grain);

    const auto runInline = [&]() {
        for (size_t first = begin; first < end;) {
            const size_t last = first + std::min(grain, end - first);
            body(first, last);
            first = last;
        }
    };

    if (!m_impl || m_impl->phase.load(std::memory_order_acquire) != kPhaseActive) {
        throw JobCancelledError();
    }
    if (m_impl->workerCount == 0 || count <= grain) {
        runInline();
        return;
    }

    const size_t parallelism = static_cast<size_t>(m_impl->workerCount) + 1;
    const size_t desiredChunks = std::min(count, parallelism * kChunksPerParallelism);
    const size_t balanced = count / desiredChunks + (count % desiredChunks != 0 ? 1u : 0u);
    const size_t chunkSize = std::max(grain, balanced);
    const size_t chunkCount = (count - 1) / chunkSize + 1;
    if (chunkCount <= 1) {
        runInline();
        return;
    }

    auto batch = std::make_shared<Impl::BatchState>();
    batch->completion = m_impl->MakeState();
    batch->body = std::move(body);
    batch->remaining.store(chunkCount, std::memory_order_relaxed);

    std::vector<std::unique_ptr<Impl::TaskNode>> nodes;
    nodes.reserve(chunkCount);
    for (size_t chunk = 0; chunk < chunkCount; ++chunk) {
        const size_t first = begin + chunk * chunkSize;
        const size_t last = std::min(end, first + chunkSize);
        auto node = std::make_unique<Impl::TaskNode>();
        node->batch = batch;
        node->first = first;
        node->last = last;
        nodes.push_back(std::move(node));
    }

    size_t enqueued = 0;
    std::exception_ptr enqueueError;
    {
        std::shared_lock<std::shared_mutex> dispatchLock(m_impl->dispatchMutex);
        if (m_impl->phase.load(std::memory_order_acquire) != kPhaseActive) {
            enqueueError = std::make_exception_ptr(JobCancelledError());
        } else {
            for (; enqueued < nodes.size(); ++enqueued) {
                const unsigned queueIndex = m_impl->SelectSubmitQueue();
                m_impl->pending.fetch_add(1, std::memory_order_relaxed);
                try {
                    m_impl->PushReserved(*m_impl->queues[queueIndex], nodes[enqueued].get());
                } catch (...) {
                    m_impl->FinishPending();
                    enqueueError = std::current_exception();
                    break;
                }
            }
        }
    }

    if (enqueueError) {
        Impl::StoreBatchError(*batch, enqueueError);
        const size_t unscheduled = nodes.size() - enqueued;
        if (batch->remaining.fetch_sub(unscheduled, std::memory_order_acq_rel) == unscheduled) {
            Impl::CompleteBatch(*batch);
        }
    }
    for (size_t i = 0; i < enqueued; ++i) nodes[i].release();

    if (enqueued > 0) m_impl->WakeAll();
    m_impl->WaitForState(*batch->completion);

    std::exception_ptr error;
    {
        std::lock_guard<std::mutex> lock(batch->errorMutex);
        error = batch->firstError;
    }
    if (error) std::rethrow_exception(error);
}

JobHandle JobSystem::ParallelForAsyncImpl(size_t begin, size_t end, size_t grain,
                                          std::function<void(size_t, size_t)> body) {
    if (begin >= end || !body) return JobHandle{};
    if (!m_impl || m_impl->phase.load(std::memory_order_acquire) != kPhaseActive) {
        std::shared_ptr<detail::JobState> state;
        if (m_impl) {
            state = m_impl->MakeState();
        } else {
            state = std::make_shared<detail::JobState>();
            state->owner = this;
        }
        Impl::CompleteStateCancelled(*state);
        return detail::JobHandleAccess::Make(std::move(state));
    }

    const size_t count = end - begin;
    grain = std::max<size_t>(1, grain);

    auto batch = std::make_shared<Impl::BatchState>();
    batch->completion = m_impl->MakeState();
    batch->body = std::move(body);

    if (m_impl->workerCount == 0) {
        batch->remaining.store(1, std::memory_order_relaxed);
        Impl::RunBatchChunk(*batch, begin, end);
        return detail::JobHandleAccess::Make(batch->completion);
    }

    size_t chunkSize = grain;
    size_t chunkCount = 1;
    if (count > grain) {
        const size_t parallelism = static_cast<size_t>(m_impl->workerCount) + 1;
        const size_t desiredChunks = std::min(count, parallelism * kChunksPerParallelism);
        const size_t balanced = count / desiredChunks + (count % desiredChunks != 0 ? 1u : 0u);
        chunkSize = std::max(grain, balanced);
        chunkCount = (count - 1) / chunkSize + 1;
    }
    batch->remaining.store(chunkCount, std::memory_order_relaxed);

    std::vector<std::unique_ptr<Impl::TaskNode>> nodes;
    nodes.reserve(chunkCount);
    for (size_t chunk = 0; chunk < chunkCount; ++chunk) {
        const size_t first = begin + chunk * chunkSize;
        const size_t last = std::min(end, first + chunkSize);
        auto node = std::make_unique<Impl::TaskNode>();
        node->batch = batch;
        node->first = first;
        node->last = last;
        nodes.push_back(std::move(node));
    }

    size_t enqueued = 0;
    std::exception_ptr enqueueError;
    {
        std::shared_lock<std::shared_mutex> dispatchLock(m_impl->dispatchMutex);
        if (m_impl->phase.load(std::memory_order_acquire) != kPhaseActive) {
            enqueueError = std::make_exception_ptr(JobCancelledError());
        } else {
            for (; enqueued < nodes.size(); ++enqueued) {
                const unsigned queueIndex = m_impl->SelectSubmitQueue();
                m_impl->pending.fetch_add(1, std::memory_order_relaxed);
                try {
                    m_impl->PushReserved(*m_impl->queues[queueIndex], nodes[enqueued].get());
                } catch (...) {
                    m_impl->FinishPending();
                    enqueueError = std::current_exception();
                    break;
                }
            }
        }
    }

    if (enqueueError) {
        Impl::StoreBatchError(*batch, enqueueError);
        const size_t unscheduled = nodes.size() - enqueued;
        if (batch->remaining.fetch_sub(unscheduled, std::memory_order_acq_rel) == unscheduled) {
            Impl::CompleteBatch(*batch);
        }
    }
    for (size_t i = 0; i < enqueued; ++i) nodes[i].release();
    if (enqueued > 0) m_impl->WakeAll();

    return detail::JobHandleAccess::Make(batch->completion);
}

void JobSystem::Shutdown(ShutdownMode mode) {
    if (!m_impl) return;
    if (m_impl->IsPermanentWorker() || m_impl->IsExecutingHere()) {
        throw std::logic_error("JobSystem::Shutdown cannot be called from its own worker");
    }
    m_impl->Shutdown(mode);
}

unsigned JobSystem::WorkerCount() const noexcept {
    return m_impl ? m_impl->workerCount : 0;
}

bool JobSystem::IsRunning() const noexcept {
    return m_impl && m_impl->phase.load(std::memory_order_acquire) == kPhaseActive;
}

bool JobSystem::IsWorkerThread() const noexcept {
    return m_impl && m_impl->IsExecutingHere();
}

size_t JobSystem::PendingJobs() const noexcept {
    return m_impl ? m_impl->pending.load(std::memory_order_acquire) : 0;
}

bool JobHandle::IsDone() const noexcept {
    return !m_state || m_state->done.load(std::memory_order_acquire);
}

bool JobHandle::IsCancelled() const noexcept {
    return m_state && m_state->cancelled.load(std::memory_order_acquire);
}

uint64_t JobHandle::Id() const noexcept {
    return m_state ? m_state->id : 0;
}

void JobHandle::Wait() const {
    if (!m_state) return;
    if (!m_state->done.load(std::memory_order_acquire)) {
        JobSystem* owner = m_state->owner;
        if (owner && owner->m_impl) owner->m_impl->WaitForState(*m_state);
    }
    if (m_state->cancelled.load(std::memory_order_acquire)) {
        throw JobCancelledError();
    }
    std::exception_ptr error;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        error = m_state->error;
    }
    if (error) std::rethrow_exception(error);
}

} // namespace lightfeather
