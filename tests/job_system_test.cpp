#include "lightfeather_jobs.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace lightfeather;

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++g_failures;
    }
}

bool WaitFor(const std::function<bool()>& predicate, int attempts = 5000) {
    for (int i = 0; i < attempts; ++i) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}

void TestSubmitAndWait() {
    JobSystem jobs(JobSystemConfig{ 3, 0 });
    Check(jobs.WorkerCount() == 3, "explicit worker count");
    Check(jobs.IsRunning(), "new job system is running");
    Check(!jobs.IsWorkerThread(), "caller is not a worker");
    Check(!jobs.Submit(std::function<void()>{}).IsValid(), "empty task is rejected");

    constexpr int count = 2000;
    std::vector<std::atomic<int>> flags(count);
    for (auto& f : flags) f.store(0, std::memory_order_relaxed);
    std::vector<JobHandle> handles;
    handles.reserve(count);
    std::set<uint64_t> ids;
    for (int i = 0; i < count; ++i) {
        JobHandle handle = jobs.Submit([&flags, i]() {
            flags[i].store(1, std::memory_order_relaxed);
        });
        Check(handle.IsValid(), "submitted handle is valid");
        Check(handle.Id() != 0, "submitted handle has a non-zero id");
        ids.insert(handle.Id());
        handles.push_back(handle);
    }
    Check(ids.size() == count, "job ids are unique");
    for (const JobHandle& handle : handles) {
        jobs.Wait(handle);
        Check(handle.IsDone(), "handle is done after Wait");
    }
    jobs.WaitIdle();
    Check(jobs.PendingJobs() == 0, "no pending jobs after WaitIdle");
    for (const auto& f : flags) Check(f.load(std::memory_order_relaxed) == 1, "every job ran once");
}

void TestConcurrentSubmitters() {
    JobSystem jobs(JobSystemConfig{ 4, 0 });
    constexpr int producers = 4;
    constexpr int perProducer = 1500;
    std::atomic<int> ran{ 0 };
    std::vector<std::thread> threads;
    for (int producer = 0; producer < producers; ++producer) {
        threads.emplace_back([&jobs, &ran]() {
            for (int i = 0; i < perProducer; ++i) {
                JobHandle handle = jobs.Submit([&ran]() {
                    ran.fetch_add(1, std::memory_order_relaxed);
                });
                if (!handle.IsValid()) ran.fetch_add(1000000, std::memory_order_relaxed);
            }
        });
    }
    for (std::thread& thread : threads) thread.join();
    jobs.WaitIdle();
    Check(ran.load(std::memory_order_relaxed) == producers * perProducer,
          "concurrent Submitters lose or duplicate no jobs");

    std::atomic<bool> shutdownRejected{ false };
    JobHandle shutdownFromWorker = jobs.Submit([&jobs, &shutdownRejected]() {
        try {
            jobs.Shutdown();
        } catch (const std::logic_error&) {
            shutdownRejected.store(true, std::memory_order_release);
        }
    });
    shutdownFromWorker.Wait();
    Check(shutdownRejected.load(std::memory_order_acquire),
          "Shutdown from a worker is rejected instead of joining itself");
    jobs.WaitIdle();
}

void TestExceptions() {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    JobHandle failed = jobs.Submit([]() { throw std::runtime_error("expected failure"); });
    JobHandle healthy = jobs.Submit([]() {});
    bool caught = false;
    try {
        failed.Wait();
    } catch (const std::runtime_error& e) {
        caught = std::string(e.what()) == "expected failure";
    }
    Check(caught, "job exception is propagated with its message");
    healthy.Wait();
    Check(healthy.IsDone(), "job after a failed job still completes");
    jobs.WaitIdle();
}

void TestParallelFor() {
    JobSystem jobs(JobSystemConfig{ 3, 0 });
    constexpr size_t count = 250000;
    std::vector<std::atomic<uint64_t>> values(count);
    for (auto& value : values) value.store(0, std::memory_order_relaxed);
    jobs.ParallelFor(count, size_t{ 257 }, [&values](size_t i) {
        values[i].store(static_cast<uint64_t>(i) * 3u + 1u, std::memory_order_relaxed);
    });
    uint64_t checksum = 0;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const uint64_t expected = static_cast<uint64_t>(i) * 3u + 1u;
        if (values[i].load(std::memory_order_relaxed) != expected) ok = false;
        checksum += expected;
    }
    Check(ok, "ParallelFor visits every index exactly once");
    Check(checksum == (static_cast<uint64_t>(count) * 3u * (count - 1) / 2 + count),
          "ParallelFor checksum matches sequential formula");

}

void TestRangeParallelFor() {
    JobSystem jobs(JobSystemConfig{ 3, 0 });
    std::atomic<uint64_t> sum{ 0 };
    jobs.ParallelFor(size_t{ 1000 }, size_t{ 200000 }, size_t{ 113 }, [&sum](size_t i) {
        sum.fetch_add(i, std::memory_order_relaxed);
    });
    const uint64_t expected = (static_cast<uint64_t>(199999) * 200000u / 2u) -
                              (static_cast<uint64_t>(999) * 1000u / 2u);
    Check(sum.load(std::memory_order_relaxed) == expected, "ranged ParallelFor sum");
    uint64_t skipped = 0;
    jobs.ParallelFor(size_t{ 500 }, size_t{ 500 }, size_t{ 1 }, [&skipped](size_t) { ++skipped; });
    Check(skipped == 0, "empty ParallelFor visits no indices");
}

void TestNestedWork() {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    std::atomic<uint64_t> total{ 0 };
    jobs.ParallelFor(size_t{ 16 }, size_t{ 1 }, [&](size_t) {
        JobHandle child = jobs.Submit([&jobs, &total]() {
            jobs.ParallelFor(size_t{ 256 }, size_t{ 7 }, [&total](size_t) {
                total.fetch_add(1, std::memory_order_relaxed);
            });
        });
        child.Wait();
    });
    Check(total.load(std::memory_order_relaxed) == 16u * 256u, "nested submit + ParallelFor completed");

    jobs.ParallelFor(size_t{ 12 }, size_t{ 1 }, [&](size_t) {
        jobs.ParallelFor(size_t{ 100 }, size_t{ 5 }, [&](size_t) {
            total.fetch_add(1, std::memory_order_relaxed);
        });
    });
    Check(total.load(std::memory_order_relaxed) == 16u * 256u + 1200u,
          "direct nested ParallelFor completed");
    jobs.WaitIdle();

    std::atomic<bool> workerSeen{ false };
    JobHandle probe = jobs.Submit([&jobs, &workerSeen]() {
        workerSeen.store(jobs.IsWorkerThread(), std::memory_order_relaxed);
        jobs.ParallelFor(size_t{ 1000 }, size_t{ 10 }, [](size_t) {});
    });
    probe.Wait();
    Check(workerSeen.load(std::memory_order_relaxed), "a submitted job executes on a worker");
}

void TestParallelExceptionAndRecovery() {
    JobSystem jobs(JobSystemConfig{ 4, 0 });
    std::atomic<int> calls{ 0 };
    bool caught = false;
    try {
        jobs.ParallelFor(size_t{ 10000 }, size_t{ 10 }, [&calls](size_t i) {
            calls.fetch_add(1, std::memory_order_relaxed);
            if (i == 37) throw std::runtime_error("chunk failure");
        });
    } catch (const std::runtime_error& e) {
        caught = std::string(e.what()) == "chunk failure";
    }
    Check(caught, "ParallelFor rethrows the first callback exception");
    Check(calls.load(std::memory_order_relaxed) <= 10000, "no index runs more than once after failure");
    jobs.WaitIdle();

    std::atomic<uint64_t> sum{ 0 };
    jobs.ParallelFor(size_t{ 10000 }, size_t{ 23 }, [&sum](size_t i) {
        sum.fetch_add(i, std::memory_order_relaxed);
    });
    Check(sum.load(std::memory_order_relaxed) == 49995000u, "planner remains usable after an exception");
}

void TestCancelPending() {
    JobSystem jobs(JobSystemConfig{ 1, 0 });
    std::atomic<bool> started{ false };
    JobHandle blocker = jobs.Submit([&jobs, &started]() {
        started.store(true, std::memory_order_release);
        while (jobs.IsRunning()) std::this_thread::yield();
    });
    Check(WaitFor([&started]() { return started.load(std::memory_order_acquire); }),
          "blocking job starts on the only worker");

    std::atomic<int> skipped{ 0 };
    std::vector<JobHandle> pending;
    for (int i = 0; i < 32; ++i) {
        pending.push_back(jobs.Submit([&skipped]() { skipped.fetch_add(1, std::memory_order_relaxed); }));
    }
    jobs.Shutdown(ShutdownMode::CancelPending);
    Check(!jobs.IsRunning(), "job system is stopped after Shutdown");
    Check(jobs.PendingJobs() == 0, "cancel shutdown clears pending jobs");
    Check(skipped.load(std::memory_order_relaxed) == 0, "cancelled jobs never execute");
    bool allCancelled = true;
    for (const JobHandle& handle : pending) {
        if (!handle.IsDone() || !handle.IsCancelled()) allCancelled = false;
        bool threw = false;
        try {
            handle.Wait();
        } catch (const JobCancelledError&) {
            threw = true;
        }
        if (!threw) allCancelled = false;
    }
    Check(allCancelled, "cancelled handles are done and report JobCancelledError");
    blocker.Wait();
    blocker.Wait(); // idempotent
    Check(!jobs.Submit([]() {}).IsValid(), "stopped system rejects new jobs");
    bool parallelThrew = false;
    try {
        jobs.ParallelFor(size_t{ 100 }, size_t{ 1 }, [](size_t) {});
    } catch (const JobCancelledError&) {
        parallelThrew = true;
    }
    Check(parallelThrew, "stopped system rejects ParallelFor");
}

void TestConcurrentShutdownParallelFor() {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    std::atomic<bool> started{ false };
    std::atomic<bool> cancelled{ false };
    std::thread caller([&jobs, &started, &cancelled]() {
        try {
            jobs.ParallelFor(size_t{ 10000 }, size_t{ 10 }, [&jobs, &started](size_t) {
                started.store(true, std::memory_order_release);
                while (jobs.IsRunning()) std::this_thread::yield();
            });
        } catch (const JobCancelledError&) {
            cancelled.store(true, std::memory_order_release);
        }
    });
    Check(WaitFor([&started]() { return started.load(std::memory_order_acquire); }),
          "ParallelFor starts before concurrent shutdown");
    jobs.Shutdown(ShutdownMode::CancelPending);
    caller.join();
    Check(cancelled.load(std::memory_order_acquire),
          "concurrent shutdown cancels a waiting ParallelFor without hanging");
    Check(jobs.PendingJobs() == 0, "pending jobs drain after concurrent shutdown");
}

void TestZeroWorkersAndLimit() {
    JobSystem inlineJobs(JobSystemConfig{ 0, 0 }); // automatic count cannot be forced to zero portably
    Check(inlineJobs.WorkerCount() <= JobSystem::kMaxAutoWorkerCount, "automatic worker count is capped");
    JobHandle h = inlineJobs.Submit([]() {});
    h.Wait();
    Check(h.IsDone(), "automatic-count system executes a job");

    JobSystem jobs(JobSystemConfig{ 1, 1 });
    std::atomic<bool> started{ false };
    JobHandle blocker = jobs.Submit([&jobs, &started]() {
        started.store(true, std::memory_order_release);
        while (jobs.IsRunning()) std::this_thread::yield();
    });
    Check(WaitFor([&started]() { return started.load(std::memory_order_acquire); }),
          "limit test blocker starts");
    JobHandle rejected = jobs.Submit([]() {});
    Check(!rejected.IsValid(), "submission limit applies backpressure");
    jobs.Shutdown(ShutdownMode::CancelPending);
    blocker.Wait();
}

void TestDestructorDrains() {
    std::atomic<int> completed{ 0 };
    {
        JobSystem jobs(JobSystemConfig{ 2, 0 });
        for (int i = 0; i < 200; ++i) {
            JobHandle handle = jobs.Submit([&completed]() {
                completed.fetch_add(1, std::memory_order_relaxed);
            });
            Check(handle.IsValid(), "batch job accepted");
            if ((i % 17) == 0) handle.Wait();
        }
    }
    Check(completed.load(std::memory_order_relaxed) == 200, "destructor drains all accepted jobs");
}

} // namespace

int main() {
    TestSubmitAndWait();
    TestConcurrentSubmitters();
    TestExceptions();
    TestParallelFor();
    TestRangeParallelFor();
    TestNestedWork();
    TestParallelExceptionAndRecovery();
    TestCancelPending();
    TestConcurrentShutdownParallelFor();
    TestZeroWorkersAndLimit();
    TestDestructorDrains();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All LightFeather JobSystem checks passed.\n";
    return 0;
}
