#include "lightfeather_memory.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <new>
#include <vector>

using namespace lightfeather;
using Clock = std::chrono::steady_clock;

namespace {

constexpr size_t kIterations = 4000000;
constexpr size_t kArenaResetInterval = 4096;
constexpr int kSamples = 9;

volatile uintptr_t g_sink = 0;

size_t SizeFor(size_t i) {
    static constexpr size_t sizes[] = { 24, 32, 48, 64, 96, 128, 192, 256 };
    return sizes[i & 7u];
}

template <typename Fn>
double MeasureMedian(Fn&& fn) {
    std::vector<double> samples;
    samples.reserve(kSamples);
    for (int sample = 0; sample < kSamples; ++sample) {
        const auto begin = Clock::now();
        fn();
        const auto end = Clock::now();
        samples.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

double RunHeap() {
    uintptr_t sink = 0;
    for (size_t i = 0; i < kIterations; ++i) {
        const size_t size = SizeFor(i);
        auto* p = static_cast<unsigned char*>(::operator new(size));
        p[0] = static_cast<unsigned char>(i);
        p[size - 1] = static_cast<unsigned char>(i >> 8);
        sink ^= reinterpret_cast<uintptr_t>(p) ^ p[0] ^ p[size - 1];
        ::operator delete(p);
    }
    g_sink = sink;
    return 0.0;
}

double RunArena(LinearArena& arena) {
    uintptr_t sink = 0;
    for (size_t i = 0; i < kIterations; ++i) {
        if ((i % kArenaResetInterval) == 0) arena.Reset();
        const size_t size = SizeFor(i);
        auto* p = static_cast<unsigned char*>(arena.Allocate(size));
        if (!p) return -1.0;
        p[0] = static_cast<unsigned char>(i);
        p[size - 1] = static_cast<unsigned char>(i >> 8);
        sink ^= reinterpret_cast<uintptr_t>(p) ^ p[0] ^ p[size - 1];
    }
    g_sink = sink;
    return 0.0;
}

} // namespace

int main() {
    LinearArena arena(8u * 1024u * 1024u, 256u * 1024u);
    if (!arena.IsValid()) {
        std::cerr << "arena initialization failed\n";
        return 1;
    }

    RunHeap();
    if (RunArena(arena) < 0.0) {
        std::cerr << "arena warmup failed\n";
        return 2;
    }

    const double heapMs = MeasureMedian([]() { (void)RunHeap(); });
    const double arenaMs = MeasureMedian([&arena]() {
        if (RunArena(arena) < 0.0) g_sink = 0;
    });
    if (arenaMs <= 0.0) {
        std::cerr << "arena benchmark failed\n";
        return 3;
    }

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "allocations=" << kIterations << " sizes=24..256 bytes\n";
    std::cout << "operator new/delete median: " << heapMs << " ms ("
              << (heapMs * 1e6 / kIterations) << " ns/op)\n";
    std::cout << "LinearArena median:        " << arenaMs << " ms ("
              << (arenaMs * 1e6 / kIterations) << " ns/op)\n";
    std::cout << "speedup:                   " << (heapMs / arenaMs) << "x\n";
    std::cout << "arena committed=" << arena.Committed() << " peakUsed=" << arena.PeakUsed() << "\n";
    return 0;
}
