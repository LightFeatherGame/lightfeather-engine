#include "lightfeather_gameplay.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace lightfeather {
namespace {

constexpr float kOverlapEpsilon = 1e-5f;

float Overlap(float aMin, float aMax, float bMin, float bMax) {
    return (std::min)(aMax, bMax) - (std::max)(aMin, bMin);
}

float CenterOf(const Bounds& b, int axis) {
    return axis == 0 ? (b.min.x + b.max.x) * 0.5f
         : axis == 1 ? (b.min.y + b.max.y) * 0.5f
                     : (b.min.z + b.max.z) * 0.5f;
}

float& AxisComponent(Vec3& v, int axis) {
    return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
}

void MoveBounds(Bounds& b, int axis, float delta) {
    AxisComponent(b.min, axis) += delta;
    AxisComponent(b.max, axis) += delta;
}

} // namespace

Bounds WorldBounds(const TransformComponent& transform, const AABBCollider& collider) {
    const Vec3 half{
        collider.halfExtents.x * std::fabs(transform.scale.x),
        collider.halfExtents.y * std::fabs(transform.scale.y),
        collider.halfExtents.z * std::fabs(transform.scale.z)
    };
    const Vec3 center = transform.position + collider.center;
    return Bounds{ center - half, center + half };
}

void PhysicsSystem::Step(World& world, float dt) {
    world.Pool<VelocityComponent>().ForEach([&](EntityId id, VelocityComponent& velocity) {
        if (TransformComponent* t = world.GetTransform(id)) {
            t->position = t->position + velocity.linear * dt;
        }
    });

    struct Entry {
        EntityId id;
        Bounds bounds;
        bool isStatic = false;
        bool trigger = false;
    };
    std::vector<Entry> entries;
    world.Pool<AABBCollider>().ForEach([&](EntityId id, const AABBCollider& collider) {
        const TransformComponent* t = world.GetTransform(id);
        if (!t) return;
        entries.push_back(Entry{ id, WorldBounds(*t, collider),
                                 collider.isStatic, collider.trigger });
    });

    // Sweep-and-prune along X: sort by min.x and only visit pairs whose X
    // intervals can overlap. Turn O(n^2) into O(n log n + k) for spread worlds.
    std::vector<size_t> order(entries.size());
    std::iota(order.begin(), order.end(), size_t{ 0 });
    std::sort(order.begin(), order.end(), [&](size_t l, size_t r) {
        const float lx = entries[l].bounds.min.x;
        const float rx = entries[r].bounds.min.x;
        return lx != rx ? lx < rx : l < r;
    });
    std::vector<float> sweepMax(entries.size());
    for (size_t idx : order) sweepMax[idx] = entries[idx].bounds.max.x;

    for (size_t oi = 0; oi < order.size(); ++oi) {
        const size_t i = order[oi];
        Entry& a = entries[i];
        sweepMax[i] = (std::max)(sweepMax[i], a.bounds.max.x);
        for (size_t oj = oi + 1; oj < order.size(); ++oj) {
            const size_t j = order[oj];
            Entry& b = entries[j];
            if (b.bounds.min.x >= sweepMax[i]) break;
            const float ox = Overlap(a.bounds.min.x, a.bounds.max.x, b.bounds.min.x, b.bounds.max.x);
            if (ox <= kOverlapEpsilon) continue;
            const float oy = Overlap(a.bounds.min.y, a.bounds.max.y, b.bounds.min.y, b.bounds.max.y);
            if (oy <= kOverlapEpsilon) continue;
            const float oz = Overlap(a.bounds.min.z, a.bounds.max.z, b.bounds.min.z, b.bounds.max.z);
            if (oz <= kOverlapEpsilon) continue;

            if (a.trigger || b.trigger) {
                if (m_onTrigger) m_onTrigger(a.id, b.id);
                continue;
            }
            if (a.isStatic && b.isStatic) continue;

            int axis = 0;
            float overlap = ox;
            if (oy < overlap) { axis = 1; overlap = oy; }
            if (oz < overlap) { axis = 2; overlap = oz; }

            const float dir = (CenterOf(b.bounds, axis) >= CenterOf(a.bounds, axis)) ? 1.0f : -1.0f;
            auto resolve = [&](Entry& entry, float delta) {
                MoveBounds(entry.bounds, axis, delta);
                if (TransformComponent* t = world.GetTransform(entry.id)) {
                    AxisComponent(t->position, axis) += delta;
                }
                if (VelocityComponent* v = world.Get<VelocityComponent>(entry.id)) {
                    AxisComponent(v->linear, axis) = 0.0f;
                }
            };

            if (a.isStatic) {
                resolve(b, dir * overlap);
            } else if (b.isStatic) {
                resolve(a, -dir * overlap);
            } else {
                resolve(a, -dir * overlap * 0.5f);
                resolve(b, dir * overlap * 0.5f);
            }
            sweepMax[i] = (std::max)(sweepMax[i], a.bounds.max.x);
        }
    }
}

NavigationGrid::NavigationGrid(int width, int height, float cellSize, Vec3 origin)
    : m_width((std::max)(0, width)),
      m_height((std::max)(0, height)),
      m_cellSize(cellSize > 0.0f ? cellSize : 1.0f),
      m_origin(origin),
      m_walkable(static_cast<size_t>(m_width) * static_cast<size_t>(m_height), 1u) {}

bool NavigationGrid::IsWalkable(int x, int y) const {
    if (x < 0 || y < 0 || x >= m_width || y >= m_height) return false;
    return m_walkable[static_cast<size_t>(y) * static_cast<size_t>(m_width) +
                      static_cast<size_t>(x)] != 0;
}

void NavigationGrid::SetWalkable(int x, int y, bool walkable) {
    if (x < 0 || y < 0 || x >= m_width || y >= m_height) return;
    m_walkable[static_cast<size_t>(y) * static_cast<size_t>(m_width) +
               static_cast<size_t>(x)] = walkable ? 1u : 0u;
}

void NavigationGrid::ResetWalkable(bool value) {
    std::fill(m_walkable.begin(), m_walkable.end(), static_cast<uint8_t>(value ? 1u : 0u));
}

PathResult NavigationGrid::FindPath(GridPos start, GridPos goal,
                                    const GridAStarConfig& config) const {
    return FindPathAStarGrid(m_width, m_height, start, goal,
                             [this](int x, int y) { return IsWalkable(x, y); }, config);
}

Vec3 NavigationGrid::CellToWorld(GridPos cell) const {
    return Vec3{ m_origin.x + (static_cast<float>(cell.x) + 0.5f) * m_cellSize,
                 m_origin.y,
                 m_origin.z + (static_cast<float>(cell.y) + 0.5f) * m_cellSize };
}

GridPos NavigationGrid::WorldToCell(const Vec3& position) const {
    return GridPos{
        static_cast<int>(std::floor((position.x - m_origin.x) / m_cellSize)),
        static_cast<int>(std::floor((position.z - m_origin.z) / m_cellSize))
    };
}

bool NavigationSystem::Plan(World& world, EntityId entity, GridPos goal) {
    if (!m_grid) return false;
    const TransformComponent* t = world.GetTransform(entity);
    if (!t) return false;
    const PathResult result = m_grid->FindPath(m_grid->WorldToCell(t->position), goal);
    if (!result.Found()) return false;

    NavigationAgent* agent = world.Get<NavigationAgent>(entity);
    if (!agent) agent = world.Add<NavigationAgent>(entity);
    if (!agent) return false;
    agent->goal = goal;
    agent->path = result.points;
    agent->nextWaypoint = agent->path.size() > 1u ? 1u : 0u;
    return true;
}

bool NavigationSystem::HasPendingWaypoints(const World& world, EntityId entity) {
    const NavigationAgent* agent = world.Get<NavigationAgent>(entity);
    return agent != nullptr && agent->nextWaypoint < agent->path.size();
}

void NavigationSystem::Update(World& world, float dt) {
    if (!m_grid) return;
    const float dtSafe = dt > kOverlapEpsilon ? dt : kOverlapEpsilon;
    std::vector<EntityId> restart;
    world.Pool<NavigationAgent>().ForEach([&](EntityId id, NavigationAgent& agent) {
        if (agent.nextWaypoint >= agent.path.size()) {
            if (agent.loop && agent.goal.x >= 0 && agent.goal.y >= 0) restart.push_back(id);
            return;
        }
        TransformComponent* t = world.GetTransform(id);
        if (!t) return;
        VelocityComponent* v = world.Get<VelocityComponent>(id);
        if (!v) v = world.Add<VelocityComponent>(id);
        if (!v) return;

        const Vec3 target = m_grid->CellToWorld(agent.path[agent.nextWaypoint]);
        const Vec3 delta = target - t->position;
        const float dist = Length(delta);
        if (dist <= agent.arrivalRadius) {
            ++agent.nextWaypoint;
            if (agent.nextWaypoint < agent.path.size()) {
                const Vec3 remaining = m_grid->CellToWorld(agent.path[agent.nextWaypoint]) - t->position;
                const float rd = Length(remaining);
                v->linear = rd > kOverlapEpsilon
                    ? remaining * ((std::min)(agent.speed, rd / dtSafe) / rd)
                    : Vec3{ 0.0f, 0.0f, 0.0f };
            } else {
                v->linear = Vec3{ 0.0f, 0.0f, 0.0f };
            }
        } else if (dist <= agent.speed * dtSafe) {
            // Final approach: move exactly onto the waypoint without overshooting.
            v->linear = delta / dtSafe;
        } else {
            v->linear = delta * (agent.speed / dist);
        }
    });
    for (EntityId id : restart) Plan(world, id, world.Get<NavigationAgent>(id)->goal);
}

} // namespace lightfeather
