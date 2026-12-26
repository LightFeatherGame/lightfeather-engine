#include "lightfeather_jobs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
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
};

struct JobHandleAccess {
    static JobHandle Make(std::shared_ptr<JobState> state) {
        return JobHandle(std::move(state));
    }
};

} // namespace detail

namespace {

constexpr unsigned kMaxConfiguredWorkerCount = 256;
constexpr unsigned kInvalidWorkerIndex = std::numeric_limits<unsigned>::max();
constexpr size_t kChunksPerParallelism = 4;
constexpr auto kWaitSlice = std::chrono::microseconds(250);

thread_local const void* t_workerOwner = nullptr;
thread_local unsigned t_workerIndex = kInvalidWorkerIndex;
thread_local const void* t_runningOwner = nullptr;
thread_local unsigned t_runningIndex = 0;
thread_local unsigned t_runningDepth = 0;

unsigned ResolveWorkerCount(unsigned requested) {
    if (requested != 0) return std::min(requested, kMaxConfiguredWorkerCount);
    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned usable = hardware > 1 ? hardware - 1 : 0;
    return std::min(usable, JobSystem::kMaxAutoWorkerCount);
}

} // namespace

struct JobSystem::Impl {
    struct BatchState {
        std::shared_ptr<detail::JobState> completion;
        std::atomic<size_t> remaining{ 0 };
        std::atomic<bool> failed{ false };
        std::mutex errorMutex;
        std::exception_ptr firstError;
    };

    struct TaskNode {
        std::function<void()> fn;
        std::shared_ptr<detail::JobState> state;
        std::shared_ptr<BatchState> batch; // non-null for internal ParallelFor chunks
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
    std::atomic<bool> running{ true };
    std::atomic<bool> stopping{ false };
    std::atomic<size_t> pending{ 0 };
    std::atomic<uint64_t> nextId{ 0 };
    std::atomic<unsigned> roundRobin{ 0 };
    std::mutex dispatchMutex;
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

    JobSystem* owner = nullptr;

    static void CompleteState(detail::JobState& state, std::exception_ptr error = {}) {
        if (error) {
            std::lock_guard<std::mutex> lock(state.mutex);
            state.error = std::move(error);
        }
        state.done.store(true, std::memory_order_release);
        state.cv.notify_all();
    }

    void WakeOne() {
        std::lock_guard<std::mutex> lock(waitMutex);
        waitCv.notify_one();
    }

    void WakeAll() {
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

    bool HasAnyTask() {
        for (auto& queue : queues) {
            std::lock_guard<std::mutex> lock(queue->mutex);
            if (!queue->tasks.empty()) return true;
        }
        return false;
    }

    TaskNode* TryTakeTask() {
        if (queues.empty()) return nullptr;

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
        if (!batch.failed.exchange(true, std::memory_order_acq_rel)) {
            std::lock_guard<std::mutex> lock(batch.errorMutex);
            batch.firstError = std::move(error);
        }
    }

    static void CompleteBatchChunk(BatchState& batch, std::exception_ptr error = {}) {
        if (error) StoreBatchError(batch, std::move(error));
        if (batch.remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            CompleteState(*batch.completion);
        }
    }

    void RunNode(TaskNode* node) {
        std::shared_ptr<detail::JobState> state = std::move(node->state);
        std::shared_ptr<BatchState> batch = std::move(node->batch);
        std::exception_ptr error;
        {
            ExecutionScope scope(this);
            try {
                node->fn();
            } catch (...) {
                error = std::current_exception();
            }
        }
        delete node;
        if (state) {
            CompleteState(*state, std::move(error));
        } else if (error && batch) {
            // ParallelFor chunks normally account for completion themselves.
            // This path keeps the batch live if an internal callable throws.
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
            if (HasAnyTask()) continue;
            if (stopping.load(std::memory_order_acquire)) break;
            waitCv.wait(lock);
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
            state->cancelled.store(true, std::memory_order_release);
            CompleteState(*state);
        } else if (batch) {
            CompleteBatchChunk(*batch, std::make_exception_ptr(JobCancelledError()));
        }
        FinishPending();
    }

    void BeginStopping() {
        stopping.store(true, std::memory_order_release);
        WakeAll();
    }

    void JoinWorkers() {
        for (auto& worker : workers) {
            if (worker.joinable()) worker.join();
        }
        workers.clear();
    }

    void Shutdown(ShutdownMode mode) {
        bool expected = true;
        if (!running.compare_exchange_strong(expected, false, std::memory_order_acq_rel)) return;

        std::vector<TaskNode*> cancelled;
        {
            std::lock_guard<std::mutex> dispatchLock(dispatchMutex);
            stopping.store(true, std::memory_order_release);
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
        queues.clear();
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
    std::unique_lock<std::mutex> dispatchLock(m_impl->dispatchMutex);
    if (!m_impl->running.load(std::memory_order_acquire) || !m_impl->ReservePending()) {
        return JobHandle{};
    }

    if (m_impl->workerCount == 0) {
        dispatchLock.unlock();
        std::exception_ptr error;
        try {
            task();
        } catch (...) {
            error = std::current_exception();
        }
        Impl::CompleteState(*state, std::move(error));
        m_impl->FinishPending();
        return detail::JobHandleAccess::Make(std::move(state));
    }

    auto node = std::make_unique<Impl::TaskNode>();
    node->fn = std::move(task);
    node->state = state;
    const unsigned queueIndex = m_impl->SelectSubmitQueue();
    try {
        m_impl->PushReserved(*m_impl->queues[queueIndex], node.get());
    } catch (...) {
        m_impl->FinishPending();
        throw;
    }
    node.release();
    dispatchLock.unlock();
    m_impl->WakeOne();
    return detail::JobHandleAccess::Make(std::move(state));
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

    if (!m_impl || !m_impl->running.load(std::memory_order_acquire)) {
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
    batch->remaining.store(chunkCount, std::memory_order_relaxed);
    auto sharedBody = std::make_shared<std::function<void(size_t, size_t)>>(std::move(body));

    std::vector<std::unique_ptr<Impl::TaskNode>> nodes;
    nodes.reserve(chunkCount);
    for (size_t chunk = 0; chunk < chunkCount; ++chunk) {
        const size_t first = begin + chunk * chunkSize;
        const size_t last = std::min(end, first + chunkSize);
        auto node = std::make_unique<Impl::TaskNode>();
        node->batch = batch;
        node->fn = [batch, sharedBody, first, last]() {
            if (!batch->failed.load(std::memory_order_acquire)) {
                try {
                    (*sharedBody)(first, last);
                } catch (...) {
                    Impl::StoreBatchError(*batch, std::current_exception());
                }
            }
            Impl::CompleteBatchChunk(*batch);
        };
        nodes.push_back(std::move(node));
    }

    size_t enqueued = 0;
    std::exception_ptr enqueueError;
    {
        std::lock_guard<std::mutex> dispatchLock(m_impl->dispatchMutex);
        if (!m_impl->running.load(std::memory_order_acquire)) {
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
            Impl::CompleteState(*batch->completion);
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
    return m_impl && m_impl->running.load(std::memory_order_acquire);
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
    if (!m_state || m_state->done.load(std::memory_order_acquire)) {
        if (m_state && m_state->cancelled.load(std::memory_order_acquire)) {
            throw JobCancelledError();
        }
        return;
    }
    JobSystem* owner = m_state->owner;
    if (owner && owner->m_impl) owner->m_impl->WaitForState(*m_state);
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
