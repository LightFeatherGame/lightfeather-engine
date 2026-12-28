#include "lightfeather_gameplay.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace lightfeather;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kSamples = 9;

template <typename Fn>
double MeasureMedian(Fn&& fn) {
    std::vector<double> samples;
    samples.reserve(kSamples);
    for (int i = 0; i < kSamples; ++i) {
        const auto begin = Clock::now();
        fn();
        const auto end = Clock::now();
        samples.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

} // namespace

int main(int argc, char** argv) {
    int count = 2000;
    int steps = 100;
    if (argc > 1) count = std::atoi(argv[1]);
    if (argc > 2) steps = std::atoi(argv[2]);
    if (count < 2) count = 2;
    if (steps < 1) steps = 1;

    World world;
    world.Reserve(static_cast<size_t>(count) + 1u);
    for (int i = 0; i < count; ++i) {
        const EntityId id = world.Create();
        world.GetTransform(id)->position = Vec3{
            static_cast<float>(i) * 1.5f,
            static_cast<float>(i % 7) * 0.2f,
            static_cast<float>(i % 11) * 0.3f
        };
        world.Add<AABBCollider>(id, AABBCollider{});
        world.Add<VelocityComponent>(id, VelocityComponent{ Vec3{ 0.01f, 0.0f, 0.0f } });
    }

    PhysicsSystem physics;
    const double ms = MeasureMedian([&]() {
        for (int s = 0; s < steps; ++s) physics.Step(world, 0.016f);
    });
    std::cout << "physics sweep-and-prune: " << count << " colliders, " << steps
              << " steps, median " << std::fixed << std::setprecision(3)
              << (ms / steps) << " ms/step (" << std::setprecision(0)
              << (1000.0 * steps / ms) << " steps/s)\n";
    return 0;
}
