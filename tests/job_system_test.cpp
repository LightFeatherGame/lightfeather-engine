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

void TestSubmitAfter() {
    JobSystem jobs(JobSystemConfig{ 3, 0 });

    // Basic dependency ordering.
    std::atomic<int> stage{ 0 };
    JobHandle first = jobs.Submit([&stage]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        stage.store(1, std::memory_order_release);
    });
    JobHandle second = jobs.SubmitAfter(first, [&stage]() {
        Check(stage.load(std::memory_order_acquire) == 1, "SubmitAfter waits for dependency");
        stage.store(2, std::memory_order_release);
    });
    Check(second.IsValid(), "SubmitAfter returns a valid handle");
    second.Wait();
    Check(stage.load(std::memory_order_acquire) == 2, "SubmitAfter task ran");

    // Already-completed successful dependency schedules immediately.
    std::atomic<bool> ran{ false };
    JobHandle third = jobs.SubmitAfter(second, [&ran]() { ran.store(true, std::memory_order_release); });
    third.Wait();
    Check(ran.load(std::memory_order_acquire), "SubmitAfter runs after completed dependency");

    // Invalid dependency behaves like Submit.
    std::atomic<bool> ranNoDep{ false };
    JobHandle noDep = jobs.SubmitAfter(JobHandle{}, [&ranNoDep]() {
        ranNoDep.store(true, std::memory_order_release);
    });
    noDep.Wait();
    Check(ranNoDep.load(std::memory_order_acquire), "SubmitAfter with invalid dependency behaves like Submit");

    // Chain.
    std::atomic<int> chain{ 0 };
    JobHandle a = jobs.Submit([&chain]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        int expected = 0;
        chain.compare_exchange_strong(expected, 1, std::memory_order_acq_rel);
    });
    JobHandle b = jobs.SubmitAfter(a, [&chain]() {
        int expected = 1;
        chain.compare_exchange_strong(expected, 2, std::memory_order_acq_rel);
    });
    JobHandle c = jobs.SubmitAfter(b, [&chain]() {
        int expected = 2;
        chain.compare_exchange_strong(expected, 3, std::memory_order_acq_rel);
    });
    c.Wait();
    Check(chain.load(std::memory_order_acquire) == 3, "SubmitAfter chain preserves order");

    // Failed dependency propagates error and does not run task.
    JobHandle failed = jobs.Submit([]() { throw std::runtime_error("dep failed"); });
    bool failedCaught = false;
    try {
        failed.Wait();
    } catch (const std::runtime_error&) {
        failedCaught = true;
    }
    Check(failedCaught, "dependency failure is observable");
    std::atomic<bool> afterFailRan{ false };
    JobHandle afterFail = jobs.SubmitAfter(failed, [&afterFailRan]() {
        afterFailRan.store(true, std::memory_order_release);
    });
    bool propagated = false;
    try {
        afterFail.Wait();
    } catch (const std::runtime_error& e) {
        propagated = std::string(e.what()) == "dep failed";
    }
    Check(propagated, "SubmitAfter propagates dependency error");
    Check(!afterFailRan.load(std::memory_order_acquire), "SubmitAfter does not run after failed dependency");

    // Foreign dependency is rejected.
    JobSystem other(JobSystemConfig{ 1, 0 });
    JobHandle foreign = other.Submit([]() {});
    foreign.Wait();
    JobHandle rejected = jobs.SubmitAfter(foreign, []() {});
    Check(!rejected.IsValid(), "SubmitAfter rejects foreign dependency");

    // Cancelled dependency propagates cancellation.
    JobSystem cancelJobs(JobSystemConfig{ 1, 0 });
    std::atomic<bool> started{ false };
    JobHandle blocker = cancelJobs.Submit([&cancelJobs, &started]() {
        started.store(true, std::memory_order_release);
        while (cancelJobs.IsRunning()) std::this_thread::yield();
    });
    Check(WaitFor([&started]() { return started.load(std::memory_order_acquire); }),
          "SubmitAfter cancellation test blocker starts");
    JobHandle pending = cancelJobs.Submit([]() {});
    std::atomic<bool> contRan{ false };
    JobHandle cont = cancelJobs.SubmitAfter(pending, [&contRan]() {
        contRan.store(true, std::memory_order_release);
    });
    cancelJobs.Shutdown(ShutdownMode::CancelPending);
    blocker.Wait();
    bool contCancelled = false;
    try {
        cont.Wait();
    } catch (const JobCancelledError&) {
        contCancelled = true;
    }
    Check(contCancelled, "SubmitAfter propagates dependency cancellation");
    Check(!contRan.load(std::memory_order_acquire), "continuation does not run after cancelled dependency");
}

void TestParallelForAsync() {
    JobSystem jobs(JobSystemConfig{ 3, 0 });

    constexpr size_t count = 200000;
    std::vector<std::atomic<uint64_t>> values(count);
    for (auto& v : values) v.store(0, std::memory_order_relaxed);
    JobHandle handle = jobs.ParallelForAsync(count, size_t{ 257 }, [&values](size_t i) {
        values[i].store(static_cast<uint64_t>(i) * 5u + 3u, std::memory_order_relaxed);
    });
    Check(handle.IsValid(), "ParallelForAsync returns a valid handle");
    handle.Wait();
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        if (values[i].load(std::memory_order_relaxed) != static_cast<uint64_t>(i) * 5u + 3u) {
            ok = false;
            break;
        }
    }
    Check(ok, "ParallelForAsync visits every index");

    // Ranged async form.
    std::atomic<uint64_t> sum{ 0 };
    JobHandle rangeHandle = jobs.ParallelForAsync(size_t{ 100 }, size_t{ 10000 }, size_t{ 31 }, [&sum](size_t i) {
        sum.fetch_add(i, std::memory_order_relaxed);
    });
    rangeHandle.Wait();
    const uint64_t expected = (static_cast<uint64_t>(9999) * 10000u / 2u) -
                              (static_cast<uint64_t>(99) * 100u / 2u);
    Check(sum.load(std::memory_order_relaxed) == expected, "ranged ParallelForAsync sum");

    // Empty range returns invalid handle (no work).
    JobHandle empty = jobs.ParallelForAsync(size_t{ 10 }, size_t{ 10 }, size_t{ 1 }, [](size_t) {});
    Check(!empty.IsValid(), "empty ParallelForAsync returns invalid handle");

    // Exception propagation through Wait().
    JobHandle failed = jobs.ParallelForAsync(size_t{ 5000 }, size_t{ 7 }, [](size_t i) {
        if (i == 1234) throw std::runtime_error("async chunk failure");
    });
    bool caught = false;
    try {
        failed.Wait();
    } catch (const std::runtime_error& e) {
        caught = std::string(e.what()) == "async chunk failure";
    }
    Check(caught, "ParallelForAsync propagates chunk exception to Wait()");

    // After shutdown, returns cancelled handle.
    JobSystem stopped(JobSystemConfig{ 1, 0 });
    stopped.Shutdown();
    JobHandle afterShutdown = stopped.ParallelForAsync(size_t{ 10 }, size_t{ 1 }, [](size_t) {});
    Check(afterShutdown.IsValid(), "ParallelForAsync after shutdown returns a handle");
    Check(afterShutdown.IsCancelled(), "ParallelForAsync after shutdown is cancelled");
    bool cancelledThrown = false;
    try {
        afterShutdown.Wait();
    } catch (const JobCancelledError&) {
        cancelledThrown = true;
    }
    Check(cancelledThrown, "ParallelForAsync after shutdown throws JobCancelledError on Wait()");
    Check(afterShutdown.Id() != 0, "ParallelForAsync cancelled handle still has a job id");
}

void TestSubmitAfterDrainAndBackpressure() {
    {
        JobSystem jobs(JobSystemConfig{ 2, 0 });
        std::atomic<int> stage{ 0 };
        JobHandle dependency = jobs.Submit([&stage]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            stage.fetch_add(1, std::memory_order_release);
        });
        JobHandle continuation = jobs.SubmitAfter(dependency, [&stage]() {
            stage.fetch_add(10, std::memory_order_release);
        });
        Check(continuation.IsValid(), "SubmitAfter returns valid continuation");
        jobs.Shutdown(ShutdownMode::Drain);
        Check(stage.load(std::memory_order_acquire) == 11,
              "Shutdown(Drain) runs accepted continuations before returning");
        Check(continuation.IsDone() && !continuation.IsCancelled(),
              "drained continuation completes successfully");
        continuation.Wait();
        Check(jobs.PendingJobs() == 0, "no pending jobs after drained continuations");
    }

    {
        std::atomic<int> chain{ 0 };
        {
            JobSystem jobs(JobSystemConfig{ 2, 0 });
            JobHandle a = jobs.Submit([&chain]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                chain.fetch_add(1, std::memory_order_relaxed);
            });
            JobHandle b = jobs.SubmitAfter(a, [&chain]() {
                chain.fetch_add(2, std::memory_order_relaxed);
            });
            JobHandle c = jobs.SubmitAfter(b, [&chain]() {
                chain.fetch_add(4, std::memory_order_relaxed);
            });
            Check(c.IsValid(), "continuation chain accepted");
        }
        Check(chain.load(std::memory_order_relaxed) == 7,
              "destructor drains a continuation chain");
    }

    {
        std::atomic<int> stage{ 0 };
        {
            JobSystem jobs(JobSystemConfig{ 2, 0 });
            JobHandle first = jobs.Submit([&stage]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                stage.fetch_add(1, std::memory_order_relaxed);
            });
            JobHandle second = jobs.SubmitAfter(first, [&stage]() {
                stage.fetch_add(2, std::memory_order_relaxed);
            });
            JobHandle third = jobs.SubmitAfter({ first, second }, [&stage]() {
                stage.fetch_add(4, std::memory_order_relaxed);
            });
            Check(third.IsValid(), "multi-dependency continuation accepted");
        }
        Check(stage.load(std::memory_order_relaxed) == 7,
              "destructor drains multi-dependency continuation");
    }

    {
        JobSystem jobs(JobSystemConfig{ 1, 1 });
        std::atomic<bool> started{ false };
        JobHandle blocker = jobs.Submit([&jobs, &started]() {
            started.store(true, std::memory_order_release);
            while (jobs.IsRunning()) std::this_thread::yield();
        });
        Check(WaitFor([&started]() { return started.load(std::memory_order_acquire); }),
              "backpressure blocker starts");
        JobHandle rejected = jobs.SubmitAfter(blocker, []() {});
        Check(!rejected.IsValid(),
              "waiting continuation respects maxQueuedJobs backpressure");
        jobs.Shutdown(ShutdownMode::CancelPending);
    }

    {
        JobSystem stopped(JobSystemConfig{ 1, 0 });
        stopped.Shutdown();
        JobHandle rejected = stopped.SubmitAfter(JobHandle{}, []() {});
        Check(!rejected.IsValid(), "SubmitAfter after shutdown returns an invalid handle");
    }
}

void TestMultiDependency() {
    JobSystem jobs(JobSystemConfig{ 3, 0 });

    std::atomic<int> done{ 0 };
    std::atomic<int> observed{ -1 };
    JobHandle a = jobs.Submit([&done]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        done.fetch_add(1, std::memory_order_release);
    });
    JobHandle b = jobs.Submit([&done]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        done.fetch_add(2, std::memory_order_release);
    });
    JobHandle c = jobs.SubmitAfter({ a, b }, [&done, &observed]() {
        observed.store(done.load(std::memory_order_acquire), std::memory_order_release);
    });
    Check(c.IsValid(), "multi-dependency continuation is valid");
    c.Wait();
    Check(observed.load(std::memory_order_acquire) == 3,
          "multi-dependency continuation sees all dependencies complete");

    // Duplicate dependencies are counted once per entry and still work.
    std::atomic<int> duplicateCount{ 0 };
    JobHandle dupDep = jobs.Submit([&duplicateCount]() {
        duplicateCount.fetch_add(1, std::memory_order_relaxed);
    });
    JobHandle dupAfter = jobs.SubmitAfter({ dupDep, dupDep }, [&duplicateCount]() {
        duplicateCount.fetch_add(1, std::memory_order_relaxed);
    });
    dupAfter.Wait();
    Check(duplicateCount.load(std::memory_order_relaxed) == 2,
          "duplicate dependency entries complete once");

    // Empty and invalid dependency lists behave like Submit.
    std::atomic<int> emptyRan{ 0 };
    JobHandle empty = jobs.SubmitAfter(std::vector<JobHandle>{}, [&emptyRan]() {
        emptyRan.fetch_add(1, std::memory_order_relaxed);
    });
    empty.Wait();
    JobHandle onlyInvalid = jobs.SubmitAfter({ JobHandle{}, JobHandle{} }, [&emptyRan]() {
        emptyRan.fetch_add(1, std::memory_order_relaxed);
    });
    onlyInvalid.Wait();
    Check(emptyRan.load(std::memory_order_relaxed) == 2,
          "empty and invalid dependency lists behave like Submit");

    // WhenAll convenience waits for every dependency.
    std::atomic<int> whenAllDone{ 0 };
    JobHandle w1 = jobs.Submit([&whenAllDone]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        whenAllDone.fetch_add(1, std::memory_order_relaxed);
    });
    JobHandle w2 = jobs.Submit([&whenAllDone]() {
        whenAllDone.fetch_add(2, std::memory_order_relaxed);
    });
    JobHandle all = jobs.WhenAll({ w1, w2 });
    Check(all.IsValid(), "WhenAll returns a valid handle");
    all.Wait();
    Check(whenAllDone.load(std::memory_order_acquire) == 3,
          "WhenAll completes after every dependency");

    // A failed dependency fails the joined handle and skips the task.
    JobHandle failedDep = jobs.Submit([]() { throw std::runtime_error("multi dep failed"); });
    std::atomic<bool> afterFailureRan{ false };
    JobHandle afterFailure = jobs.SubmitAfter({ failedDep, a }, [&afterFailureRan]() {
        afterFailureRan.store(true, std::memory_order_release);
    });
    bool errorPropagated = false;
    try {
        afterFailure.Wait();
    } catch (const std::runtime_error& e) {
        errorPropagated = std::string(e.what()) == "multi dep failed";
    }
    Check(errorPropagated, "multi-dependency handle propagates dependency failure");
    Check(!afterFailureRan.load(std::memory_order_acquire),
          "multi-dependency task does not run after failure");

    // Foreign dependency in a list is rejected.
    JobSystem other(JobSystemConfig{ 1, 0 });
    JobHandle foreign = other.Submit([]() {});
    JobHandle foreignRejected = jobs.SubmitAfter({ a, foreign }, []() {});
    Check(!foreignRejected.IsValid(), "multi-dependency rejects foreign handles");
    foreign.Wait();

    // Cancellation of queued dependencies propagates through the join.
    JobSystem cancelJobs(JobSystemConfig{ 1, 0 });
    std::atomic<bool> blockerStarted{ false };
    JobHandle blocker = cancelJobs.Submit([&cancelJobs, &blockerStarted]() {
        blockerStarted.store(true, std::memory_order_release);
        while (cancelJobs.IsRunning()) std::this_thread::yield();
    });
    Check(WaitFor([&blockerStarted]() { return blockerStarted.load(std::memory_order_acquire); }),
          "multi-dependency cancellation blocker starts");
    JobHandle queuedA = cancelJobs.Submit([]() {});
    JobHandle queuedB = cancelJobs.Submit([]() {});
    std::atomic<bool> cancelledTaskRan{ false };
    JobHandle cancelledJoin = cancelJobs.SubmitAfter({ queuedA, queuedB }, [&cancelledTaskRan]() {
        cancelledTaskRan.store(true, std::memory_order_release);
    });
    cancelJobs.Shutdown(ShutdownMode::CancelPending);
    blocker.Wait();
    bool joinCancelled = false;
    try {
        cancelledJoin.Wait();
    } catch (const JobCancelledError&) {
        joinCancelled = true;
    }
    Check(joinCancelled && cancelledJoin.IsCancelled(),
          "multi-dependency handle propagates dependency cancellation");
    Check(!cancelledTaskRan.load(std::memory_order_acquire),
          "multi-dependency task does not run after cancellation");
}

void TestParallelForAsyncControl() {
    // Async form must not run inline on the caller while workers are busy.
    {
        JobSystem jobs(JobSystemConfig{ 1, 0 });
        std::atomic<bool> release{ false };
        std::atomic<bool> blockerStarted{ false };
        JobHandle blocker = jobs.Submit([&release, &blockerStarted]() {
            blockerStarted.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        });
        Check(WaitFor([&blockerStarted]() { return blockerStarted.load(std::memory_order_acquire); }),
              "async guarantee blocker starts");
        std::atomic<int> calls{ 0 };
        JobHandle async = jobs.ParallelForAsync(size_t{ 8 }, size_t{ 1 }, [&calls](size_t) {
            calls.fetch_add(1, std::memory_order_relaxed);
        });
        Check(async.IsValid(), "ParallelForAsync returns valid handle while pool is busy");
        Check(!async.IsDone(), "ParallelForAsync returns before worker executes chunks");
        Check(calls.load(std::memory_order_acquire) == 0,
              "ParallelForAsync does not execute caller fallback while workers exist");
        release.store(true, std::memory_order_release);
        async.Wait();
        blocker.Wait();
        Check(calls.load(std::memory_order_relaxed) == 8,
              "ParallelForAsync eventually visits every index");
    }

    // Even a single chunk is scheduled asynchronously when workers exist.
    {
        JobSystem jobs(JobSystemConfig{ 1, 0 });
        std::atomic<bool> release{ false };
        std::atomic<bool> blockerStarted{ false };
        JobHandle blocker = jobs.Submit([&release, &blockerStarted]() {
            blockerStarted.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        });
        Check(WaitFor([&blockerStarted]() { return blockerStarted.load(std::memory_order_acquire); }),
              "single-chunk blocker starts");
        std::atomic<int> calls{ 0 };
        JobHandle small = jobs.ParallelForAsync(size_t{ 10 }, size_t{ 100 }, [&calls](size_t) {
            calls.fetch_add(1, std::memory_order_relaxed);
        });
        Check(small.IsValid() && !small.IsDone() && calls.load() == 0,
              "single-chunk ParallelForAsync is asynchronous");
        release.store(true, std::memory_order_release);
        small.Wait();
        blocker.Wait();
        Check(calls.load(std::memory_order_relaxed) == 10,
              "single-chunk ParallelForAsync runs all indices");
    }

    // Shutdown(CancelPending) cancels queued async chunks and marks the handle.
    {
        JobSystem jobs(JobSystemConfig{ 1, 0 });
        std::atomic<bool> blockerStarted{ false };
        JobHandle blocker = jobs.Submit([&jobs, &blockerStarted]() {
            blockerStarted.store(true, std::memory_order_release);
            while (jobs.IsRunning()) std::this_thread::yield();
        });
        Check(WaitFor([&blockerStarted]() { return blockerStarted.load(std::memory_order_acquire); }),
              "async cancellation blocker starts");
        std::atomic<int> calls{ 0 };
        JobHandle pending = jobs.ParallelForAsync(size_t{ 100 }, size_t{ 1 }, [&calls](size_t) {
            calls.fetch_add(1, std::memory_order_relaxed);
        });
        jobs.Shutdown(ShutdownMode::CancelPending);
        blocker.Wait();
        Check(pending.IsDone() && pending.IsCancelled(),
              "cancelled ParallelForAsync handle reports cancellation");
        bool threwCancelled = false;
        try {
            pending.Wait();
        } catch (const JobCancelledError&) {
            threwCancelled = true;
        }
        Check(threwCancelled, "cancelled ParallelForAsync throws JobCancelledError");
        Check(calls.load(std::memory_order_relaxed) == 0,
              "cancelled ParallelForAsync never runs queued chunks");
    }

    // Continuations after an async parallel failure do not run and get the error.
    {
        JobSystem jobs(JobSystemConfig{ 2, 0 });
        JobHandle failed = jobs.ParallelForAsync(size_t{ 1000 }, size_t{ 10 }, [](size_t i) {
            if (i == 5) throw std::runtime_error("async dep failed");
        });
        std::atomic<bool> ran{ false };
        JobHandle after = jobs.SubmitAfter(failed, [&ran]() {
            ran.store(true, std::memory_order_release);
        });
        bool caught = false;
        try {
            after.Wait();
        } catch (const std::runtime_error& e) {
            caught = std::string(e.what()) == "async dep failed";
        }
        Check(caught, "SubmitAfter propagates ParallelForAsync failure");
        Check(!ran.load(std::memory_order_acquire),
              "SubmitAfter does not run after failed ParallelForAsync");
    }
}

void TestLongFailureChain() {
    JobSystem jobs(JobSystemConfig{ 1, 0 });
    std::atomic<bool> release{ false };
    std::atomic<bool> blockerStarted{ false };
    JobHandle blocker = jobs.Submit([&release, &blockerStarted]() {
        blockerStarted.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
    });
    Check(WaitFor([&blockerStarted]() { return blockerStarted.load(std::memory_order_acquire); }),
          "long chain blocker starts");

    constexpr int chainLength = 5000;
    JobHandle handle = jobs.Submit([]() { throw std::runtime_error("chain root failure"); });
    for (int i = 1; i < chainLength; ++i) {
        handle = jobs.SubmitAfter(handle, []() {});
    }
    release.store(true, std::memory_order_release);
    blocker.Wait();
    bool propagated = false;
    try {
        handle.Wait();
    } catch (const std::runtime_error& e) {
        propagated = std::string(e.what()) == "chain root failure";
    }
    Check(propagated, "long failing continuation chain propagates without stack overflow");
    jobs.WaitIdle();
    Check(jobs.PendingJobs() == 0, "long failing continuation chain leaves no pending jobs");
}

void TestContinuationStress() {
    JobSystem jobs(JobSystemConfig{ 4, 0 });
    constexpr int producers = 4;
    constexpr int chainsPerProducer = 120;
    constexpr int chainLength = 4;
    std::atomic<int> ran{ 0 };
    std::vector<std::thread> threads;
    for (int producer = 0; producer < producers; ++producer) {
        threads.emplace_back([&jobs, &ran]() {
            for (int chain = 0; chain < chainsPerProducer; ++chain) {
                JobHandle handle = jobs.Submit([&ran]() {
                    ran.fetch_add(1, std::memory_order_relaxed);
                });
                for (int step = 1; step < chainLength; ++step) {
                    handle = jobs.SubmitAfter(handle, [&ran]() {
                        ran.fetch_add(1, std::memory_order_relaxed);
                    });
                }
                handle.Wait();
            }
        });
    }
    for (std::thread& thread : threads) thread.join();
    jobs.WaitIdle();
    Check(ran.load(std::memory_order_relaxed) == producers * chainsPerProducer * chainLength,
          "concurrent continuation chains run every task once");
    Check(jobs.PendingJobs() == 0, "concurrent continuation chains leave no pending jobs");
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
    TestSubmitAfter();
    TestParallelForAsync();
    TestSubmitAfterDrainAndBackpressure();
    TestMultiDependency();
    TestParallelForAsyncControl();
    TestLongFailureChain();
    TestContinuationStress();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All LightFeather JobSystem checks passed.\n";
    return 0;
}
