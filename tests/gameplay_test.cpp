#include "lightfeather_gameplay.h"

#include <cmath>
#include <iostream>
#include <vector>

using namespace lightfeather;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++g_failures;
    }
}

void TestWorldBoundsAndPhysics() {
    World world;
    const EntityId mover = world.Create();
    TransformComponent tm;
    tm.position = Vec3{ -0.3f, 0.0f, 0.0f };
    tm.scale = Vec3{ 2.0f, 1.0f, 1.0f };
    world.SetTransform(mover, tm);
    world.Add<VelocityComponent>(mover, VelocityComponent{ Vec3{ 5.0f, 0.0f, 0.0f } });
    world.Add<AABBCollider>(mover, AABBCollider{ Vec3{ 0.0f, 0.0f, 0.0f },
                                                 Vec3{ 0.5f, 0.5f, 0.5f } });

    const EntityId wall = world.Create();
    TransformComponent tw;
    tw.position = Vec3{ 1.0f, 0.0f, 0.0f };
    world.SetTransform(wall, tw);
    world.Add<AABBCollider>(wall, AABBCollider{ Vec3{ 0.0f, 0.0f, 0.0f },
                                                Vec3{ 0.5f, 0.5f, 0.5f }, true, false });

    const Bounds scaled = WorldBounds(*world.GetTransform(mover), *world.Get<AABBCollider>(mover));
    Check(std::fabs(scaled.min.x - (-1.3f)) < 1e-5f && std::fabs(scaled.max.x - 0.7f) < 1e-5f,
          "WorldBounds applies entity scale");

    PhysicsSystem physics;
    physics.Step(world, 0.2f);
    Check(world.GetTransform(mover)->position.x < 0.001f,
          "static wall stops the moving box without penetration");
    Check(world.Get<VelocityComponent>(mover)->linear.x == 0.0f,
          "velocity along the collision axis is zeroed");
    Check(world.GetTransform(wall)->position.x == 1.0f, "static body is not moved");
}

void TestDynamicAndTriggerPairs() {
    World world;
    const EntityId a = world.Create();
    const EntityId b = world.Create();
    world.Add<AABBCollider>(a, AABBCollider{});
    world.Add<AABBCollider>(b, AABBCollider{});
    world.GetTransform(a)->position = Vec3{ 0.4f, 0.0f, 0.0f };
    world.GetTransform(b)->position = Vec3{ -0.4f, 0.0f, 0.0f };
    world.Add<VelocityComponent>(a, VelocityComponent{ Vec3{ -1.0f, 0.0f, 0.0f } });
    world.Add<VelocityComponent>(b, VelocityComponent{ Vec3{ 1.0f, 0.0f, 0.0f } });

    PhysicsSystem physics;
    physics.Step(world, 0.016f);
    const float separation = world.GetTransform(a)->position.x - world.GetTransform(b)->position.x;
    Check(separation >= 0.999f, "two dynamic boxes are separated by half-overlap each");

    world.Get<AABBCollider>(b)->trigger = true;
    world.GetTransform(a)->position = Vec3{ 0.2f, 0.0f, 0.0f };
    world.GetTransform(b)->position = Vec3{ -0.2f, 0.0f, 0.0f };
    int triggers = 0;
    EntityId first{};
    EntityId second{};
    physics.SetTriggerCallback([&](EntityId x, EntityId y) {
        ++triggers;
        first = x;
        second = y;
    });
    physics.Step(world, 0.016f);
    Check(triggers == 1 && ((first == a && second == b) || (first == b && second == a)),
          "trigger overlap fires the callback with both entities");
    Check(std::fabs(world.GetTransform(a)->position.x - 0.2f) < 1e-5f,
          "trigger overlap does not push bodies apart");
}

void TestNavigationGrid() {
    NavigationGrid grid(6, 4, 2.0f, Vec3{ -6.0f, 1.0f, -4.0f });
    const Vec3 cellWorld = grid.CellToWorld(GridPos{ 2, 1 });
    Check(std::fabs(cellWorld.x - (-1.0f)) < 1e-5f && cellWorld.y == 1.0f &&
          std::fabs(cellWorld.z - (-1.0f)) < 1e-5f, "CellToWorld uses cell center and origin");
    Check(grid.WorldToCell(cellWorld) == GridPos{ 2, 1 }, "WorldToCell round-trips CellToWorld");

    for (int y = 0; y < 3; ++y) grid.SetWalkable(2, y, false);
    const PathResult path = grid.FindPath(GridPos{ 0, 0 }, GridPos{ 3, 0 });
    Check(path.Found() && path.points.front() == GridPos{ 0, 0 } &&
          path.points.back() == GridPos{ 3, 0 }, "A* finds a path around the obstacle");
    for (const GridPos p : path.points) {
        Check(grid.IsWalkable(p.x, p.y), "path never crosses blocked cells");
    }
    Check(path.cost > 3.0f, "detour costs more than a straight line");

    grid.SetWalkable(5, 3, false);
    Check(grid.FindPath(GridPos{ 0, 0 }, GridPos{ 5, 3 }).status == PathStatus::NotFound,
          "blocked goal returns NotFound");
    Check(grid.FindPath(GridPos{ -1, 0 }, GridPos{ 0, 0 }).status == PathStatus::InvalidInput,
          "out-of-bounds start returns InvalidInput");
    grid.ResetWalkable(false);
    Check(!grid.IsWalkable(0, 0) && !grid.IsWalkable(5, 3), "ResetWalkable clears all cells");
}

void TestNavigationSystem() {
    NavigationGrid grid(6, 5, 1.0f, Vec3{ 0.0f, 0.0f, 0.0f });
    for (int y = 0; y < 4; ++y) grid.SetWalkable(2, y, false);

    World world;
    const EntityId agent = world.Create();
    world.GetTransform(agent)->position = grid.CellToWorld(GridPos{ 0, 0 });
    world.Add<AABBCollider>(agent, AABBCollider{ Vec3{}, Vec3{ 0.2f, 0.2f, 0.2f } });
    auto& navAgent = *world.Add<NavigationAgent>(agent);
    navAgent.speed = 4.0f;
    navAgent.arrivalRadius = 0.02f;

    NavigationSystem nav(&grid);
    PhysicsSystem physics;
    Check(nav.Plan(world, agent, GridPos{ 3, 0 }), "Plan computes a path");
    Check(NavigationSystem::HasPendingWaypoints(world, agent), "agent has waypoints to follow");

    for (int i = 0; i < 400 && NavigationSystem::HasPendingWaypoints(world, agent); ++i) {
        nav.Update(world, 0.016f);
        physics.Step(world, 0.016f);
    }
    Check(!NavigationSystem::HasPendingWaypoints(world, agent), "agent reaches the final waypoint");
    const GridPos arrived = grid.WorldToCell(world.GetTransform(agent)->position);
    Check(arrived == GridPos{ 3, 0 }, "agent arrives at the goal cell");
    Check(Length(world.Get<VelocityComponent>(agent)->linear) < 1e-5f,
          "agent stops after reaching the goal");

    Check(!nav.Plan(world, agent, GridPos{ 2, 2 }), "Plan rejects an unreachable goal");
}

void TestLargeColliderWorld() {
    constexpr int kCount = 1024;
    World world;
    world.Reserve(static_cast<size_t>(kCount) + 1u);
    std::vector<EntityId> statics;
    statics.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        const EntityId id = world.Create();
        world.GetTransform(id)->position = Vec3{ static_cast<float>(i) * 2.0f, 0.0f, 0.0f };
        world.Add<AABBCollider>(id, AABBCollider{ Vec3{}, Vec3{ 0.5f, 0.5f, 0.5f }, true, false });
        statics.push_back(id);
    }
    const EntityId mover = world.Create();
    world.GetTransform(mover)->position = Vec3{ 1000.3f, 0.0f, 0.0f };
    world.Add<AABBCollider>(mover, AABBCollider{});

    PhysicsSystem physics;
    physics.Step(world, 0.016f);
    Check(std::fabs(world.GetTransform(mover)->position.x - 1001.0f) < 1e-4f,
          "sweep-and-prune resolves the overlapping body among 1024 static colliders");
    bool staticsIntact = true;
    for (int i = 0; i < kCount; ++i) {
        if (std::fabs(world.GetTransform(statics[i])->position.x -
                      static_cast<float>(i) * 2.0f) > 1e-5f) staticsIntact = false;
    }
    Check(staticsIntact, "static broadphase entries never move");
}

} // namespace

int main() {
    TestWorldBoundsAndPhysics();
    TestDynamicAndTriggerPairs();
    TestNavigationGrid();
    TestNavigationSystem();
    TestLargeColliderWorld();
    std::cout << "gameplay: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
