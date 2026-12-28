#pragma once
#include "lightfeather_pathfinding.h"
#include "lightfeather_scene.h"
#include <cstdint>
#include <functional>
#include <vector>

// ------------------------------------------------------------
// LightFeather Engine - gameplay systems
// Velocity-driven AABB physics (broadphase over dense collider pools,
// minimum-translation-axis resolution, triggers) and grid navigation on
// top of lightfeather-pathfinding. Systems operate on World components;
// register NavigationSystem before PhysicsSystem to let physics integrate
// and resolve collisions in the same frame.
// ------------------------------------------------------------
namespace lightfeather {

struct VelocityComponent {
    Vec3 linear{ 0.0f, 0.0f, 0.0f };
};

struct AABBCollider {
    Vec3 center{ 0.0f, 0.0f, 0.0f };
    Vec3 halfExtents{ 0.5f, 0.5f, 0.5f };
    bool isStatic = false;
    bool trigger = false;
};

struct Bounds {
    Vec3 min{ 0.0f, 0.0f, 0.0f };
    Vec3 max{ 0.0f, 0.0f, 0.0f };
};

// Axis-aligned world bounds of a collider under its entity's transform.
Bounds WorldBounds(const TransformComponent& transform, const AABBCollider& collider);

class PhysicsSystem final {
public:
    using TriggerFn = std::function<void(EntityId, EntityId)>;

    void SetTriggerCallback(TriggerFn fn) { m_onTrigger = std::move(fn); }

    // Integrates VelocityComponent into TransformComponent.position, then
    // resolves overlapping non-trigger AABBCollider pairs by minimum axis.
    void Step(World& world, float dt);

private:
    TriggerFn m_onTrigger;
};

// XZ navigation grid; cell (x, y) maps to world (x, origin.y, y).
class NavigationGrid final {
public:
    NavigationGrid(int width = 16, int height = 16, float cellSize = 1.0f,
                   Vec3 origin = Vec3{ 0.0f, 0.0f, 0.0f });

    int Width() const noexcept { return m_width; }
    int Height() const noexcept { return m_height; }
    float CellSize() const noexcept { return m_cellSize; }
    const Vec3& Origin() const noexcept { return m_origin; }

    bool IsWalkable(int x, int y) const;
    void SetWalkable(int x, int y, bool walkable);
    void ResetWalkable(bool value = true);

    PathResult FindPath(GridPos start, GridPos goal,
                        const GridAStarConfig& config = GridAStarConfig{}) const;
    Vec3 CellToWorld(GridPos cell) const;
    GridPos WorldToCell(const Vec3& position) const;

private:
    int m_width;
    int m_height;
    float m_cellSize;
    Vec3 m_origin;
    std::vector<uint8_t> m_walkable;
};

struct NavigationAgent {
    float speed = 2.0f;
    float arrivalRadius = 0.08f;
    GridPos goal{ -1, -1 };
    std::vector<GridPos> path;
    size_t nextWaypoint = 0;
    bool loop = false;
};

class NavigationSystem final {
public:
    explicit NavigationSystem(const NavigationGrid* grid = nullptr) : m_grid(grid) {}
    void SetGrid(const NavigationGrid& grid) { m_grid = &grid; }
    const NavigationGrid* Grid() const noexcept { return m_grid; }

    // Plans a path from the entity's current cell to goal; returns false if
    // no grid, no transform or no path exists.
    bool Plan(World& world, EntityId entity, GridPos goal);

    // Sets VelocityComponent toward the next waypoint; call before PhysicsSystem::Step.
    void Update(World& world, float dt);

    static bool HasPendingWaypoints(const World& world, EntityId entity);

private:
    const NavigationGrid* m_grid;
};

} // namespace lightfeather
