#include "lightfeather_jobs.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <vector>

using namespace lightfeather;
using Clock = std::chrono::steady_clock;

namespace {

constexpr size_t kItemCount = 6u * 1024u * 1024u;
constexpr size_t kGrain = 2048;
constexpr int kRounds = 24;
constexpr int kSamples = 7;

uint32_t HashItem(size_t index) {
    uint32_t x = static_cast<uint32_t>(index) ^ 0x9E3779B9u;
    for (int round = 0; round < kRounds; ++round) {
        x ^= x >> 16;
        x *= 0x7FEB352Du;
        x ^= x >> 15;
        x *= 0x846CA68Bu;
        x ^= x >> 16;
        x += static_cast<uint32_t>(round * 0x9E37u);
    }
    return x;
}

uint32_t RunSequential(std::vector<uint32_t>& out) {
    for (size_t i = 0; i < out.size(); ++i) out[i] = HashItem(i);
    uint32_t checksum = 0;
    for (uint32_t value : out) checksum ^= value;
    return checksum;
}

uint32_t RunParallel(JobSystem& jobs, std::vector<uint32_t>& out) {
    jobs.ParallelFor(out.size(), kGrain, [&out](size_t i) { out[i] = HashItem(i); });
    uint32_t checksum = 0;
    for (uint32_t value : out) checksum ^= value;
    return checksum;
}

double MedianMs(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

} // namespace

int main() {
    JobSystemConfig config;
    JobSystem jobs(config);
    std::vector<uint32_t> expected(kItemCount);
    std::vector<uint32_t> actual(kItemCount);

    const uint32_t expectedChecksum = RunSequential(expected);
    const uint32_t actualChecksum = RunParallel(jobs, actual);
    if (expectedChecksum != actualChecksum || expected != actual) {
        std::cerr << "benchmark checksum mismatch\n";
        return 1;
    }

    std::vector<double> sequential;
    std::vector<double> parallel;
    for (int i = 0; i < kSamples; ++i) {
        const auto seqStart = Clock::now();
        const uint32_t seqCheck = RunSequential(actual);
        const auto seqEnd = Clock::now();
        if (seqCheck != expectedChecksum) return 2;
        sequential.push_back(std::chrono::duration<double, std::milli>(seqEnd - seqStart).count());

        const auto parStart = Clock::now();
        const uint32_t parCheck = RunParallel(jobs, actual);
        const auto parEnd = Clock::now();
        if (parCheck != expectedChecksum) return 3;
        parallel.push_back(std::chrono::duration<double, std::milli>(parEnd - parStart).count());
    }

    const double seqMs = MedianMs(sequential);
    const double parMs = MedianMs(parallel);
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "workers=" << jobs.WorkerCount() + 1 << " (including caller)"
              << " items=" << kItemCount << " grain=" << kGrain << "\n";
    std::cout << "sequential median: " << seqMs << " ms\n";
    std::cout << "parallel median:   " << parMs << " ms\n";
    std::cout << "speedup:           " << (seqMs / parMs) << "x\n";
    return 0;
}
