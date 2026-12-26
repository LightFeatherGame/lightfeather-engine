#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lightfeather {

inline constexpr const char* kPathfindingVersion = "1.1.0";

struct GridPos {
    int x = 0;
    int y = 0;

    bool operator==(const GridPos& o) const { return x == o.x && y == o.y; }
    bool operator!=(const GridPos& o) const { return !(*this == o); }
};

struct GridPosHash {
    size_t operator()(const GridPos& p) const noexcept {
        // Mix two 32-bit ints into size_t.
        const uint64_t a = static_cast<uint32_t>(p.x);
        const uint64_t b = static_cast<uint32_t>(p.y);
        return static_cast<size_t>((a << 32) ^ b ^ (b << 16) ^ (a >> 1));
    }
};

enum class PathStatus : uint8_t {
    Found = 0,
    NotFound,
    InvalidInput
};

struct PathResult {
    PathStatus status = PathStatus::NotFound;
    std::vector<GridPos> points; // includes start and goal when found
    float cost = 0.0f;
    size_t visited = 0; // nodes popped/expanded

    bool Found() const { return status == PathStatus::Found; }
};

enum class NeighborMode : uint8_t {
    FourWay = 0,
    EightWay = 1
};

struct GridAStarConfig {
    NeighborMode neighbors = NeighborMode::EightWay;
    bool allowDiagonalCornerCutting = false; // only used for EightWay
    float cardinalCost = 1.0f;
    float diagonalCost = 1.41421356237f; // sqrt(2)
};

inline float HeuristicManhattan(const GridPos& a, const GridPos& b) {
    const float dx = static_cast<float>(a.x > b.x ? a.x - b.x : b.x - a.x);
    const float dy = static_cast<float>(a.y > b.y ? a.y - b.y : b.y - a.y);
    return dx + dy;
}

inline float HeuristicEuclidean(const GridPos& a, const GridPos& b) {
    const float dx = static_cast<float>(a.x - b.x);
    const float dy = static_cast<float>(a.y - b.y);
    return std::sqrt(dx * dx + dy * dy);
}

inline float HeuristicOctile(const GridPos& a, const GridPos& b, float cardinal = 1.0f, float diagonal = 1.41421356237f) {
    const float dx = static_cast<float>(a.x > b.x ? a.x - b.x : b.x - a.x);
    const float dy = static_cast<float>(a.y > b.y ? a.y - b.y : b.y - a.y);
    const float m = dx < dy ? dx : dy;
    return cardinal * (dx + dy) + (diagonal - 2.0f * cardinal) * m;
}

namespace detail {

struct NodeRecord {
    float g = std::numeric_limits<float>::infinity();
    GridPos parent{ -1, -1 };
    bool hasParent = false;
    bool closed = false;
};

struct OpenItem {
    GridPos pos;
    float f = 0.0f;
    float g = 0.0f;
};

struct OpenItemCompare {
    bool operator()(const OpenItem& a, const OpenItem& b) const {
        // min-heap by f, then by g (prefer larger g = closer to goal)
        if (a.f != b.f) return a.f > b.f;
        return a.g < b.g;
    }
};

inline bool InBounds(int x, int y, int width, int height) {
    return x >= 0 && y >= 0 && x < width && y < height;
}

} // namespace detail

// Grid A* pathfinding.
// isWalkable(x,y) must return true for traversable cells. It is not called for out-of-bounds.
template <typename IsWalkableFn,
          typename = std::enable_if_t<std::is_invocable_r_v<bool, IsWalkableFn, int, int>>>
inline PathResult FindPathAStarGrid(int width, int height, GridPos start, GridPos goal,
                                    IsWalkableFn&& isWalkable,
                                    const GridAStarConfig& config = GridAStarConfig{}) {
    PathResult result;
    if (width <= 0 || height <= 0) {
        result.status = PathStatus::InvalidInput;
        return result;
    }
    if (!detail::InBounds(start.x, start.y, width, height) ||
        !detail::InBounds(goal.x, goal.y, width, height)) {
        result.status = PathStatus::InvalidInput;
        return result;
    }
    if (!isWalkable(start.x, start.y) || !isWalkable(goal.x, goal.y)) {
        result.status = PathStatus::NotFound;
        return result;
    }

    if (start == goal) {
        result.status = PathStatus::Found;
        result.points = { start };
        result.cost = 0.0f;
        result.visited = 1;
        return result;
    }

    const auto heuristic = [&](const GridPos& p) -> float {
        if (config.neighbors == NeighborMode::EightWay) {
            return HeuristicOctile(p, goal, config.cardinalCost, config.diagonalCost);
        }
        return HeuristicManhattan(p, goal) * config.cardinalCost;
    };

    std::unordered_map<GridPos, detail::NodeRecord, GridPosHash> nodes;
    nodes.reserve(static_cast<size_t>(width * height) / 4 + 16);

    std::priority_queue<detail::OpenItem, std::vector<detail::OpenItem>, detail::OpenItemCompare> open;

    detail::NodeRecord startRec;
    startRec.g = 0.0f;
    nodes[start] = startRec;
    open.push(detail::OpenItem{ start, heuristic(start), 0.0f });

    const int dirs4[4][2] = { {1,0}, {-1,0}, {0,1}, {0,-1} };
    const int dirs8[8][2] = { {1,0}, {-1,0}, {0,1}, {0,-1}, {1,1}, {1,-1}, {-1,1}, {-1,-1} };

    while (!open.empty()) {
        const detail::OpenItem cur = open.top();
        open.pop();

        auto it = nodes.find(cur.pos);
        if (it == nodes.end()) continue;
        detail::NodeRecord& rec = it->second;
        if (rec.closed) continue;
        // Skip stale queue entries.
        if (cur.g != rec.g) continue;

        rec.closed = true;
        ++result.visited;

        if (cur.pos == goal) {
            // Reconstruct path.
            std::vector<GridPos> rev;
            GridPos p = cur.pos;
            for (;;) {
                rev.push_back(p);
                auto nit = nodes.find(p);
                if (nit == nodes.end() || !nit->second.hasParent) break;
                p = nit->second.parent;
            }
            std::reverse(rev.begin(), rev.end());
            result.status = PathStatus::Found;
            result.points = std::move(rev);
            result.cost = rec.g;
            return result;
        }

        const int dirCount = (config.neighbors == NeighborMode::EightWay) ? 8 : 4;
        for (int i = 0; i < dirCount; ++i) {
            const int dx = (config.neighbors == NeighborMode::EightWay) ? dirs8[i][0] : dirs4[i][0];
            const int dy = (config.neighbors == NeighborMode::EightWay) ? dirs8[i][1] : dirs4[i][1];
            const int nx = cur.pos.x + dx;
            const int ny = cur.pos.y + dy;
            if (!detail::InBounds(nx, ny, width, height)) continue;
            if (!isWalkable(nx, ny)) continue;

            const bool diagonal = (dx != 0 && dy != 0);
            if (diagonal && !config.allowDiagonalCornerCutting) {
                // Prevent squeezing through corners.
                if (!isWalkable(cur.pos.x + dx, cur.pos.y) || !isWalkable(cur.pos.x, cur.pos.y + dy)) {
                    continue;
                }
            }

            const float stepCost = diagonal ? config.diagonalCost : config.cardinalCost;
            const float tentativeG = rec.g + stepCost;
            const GridPos next{ nx, ny };

            auto& nextRec = nodes[next]; // default-constructs if missing
            if (nextRec.closed) continue;
            if (!nextRec.hasParent && !(next == start) && nextRec.g == std::numeric_limits<float>::infinity()) {
                // fresh node, ok
            }
            if (tentativeG < nextRec.g) {
                nextRec.g = tentativeG;
                nextRec.parent = cur.pos;
                nextRec.hasParent = true;
                const float f = tentativeG + heuristic(next);
                open.push(detail::OpenItem{ next, f, tentativeG });
            }
        }
    }

    result.status = PathStatus::NotFound;
    return result;
}

// Convenience overload for a flat row-major walkable map (true = walkable).
inline PathResult FindPathAStarGrid(int width, int height, GridPos start, GridPos goal,
                                    const std::vector<uint8_t>& walkable,
                                    const GridAStarConfig& config = GridAStarConfig{}) {
    if (width <= 0 || height <= 0 || walkable.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        PathResult bad;
        bad.status = PathStatus::InvalidInput;
        return bad;
    }
    return FindPathAStarGrid(width, height, start, goal,
        [&](int x, int y) -> bool {
            return walkable[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] != 0;
        },
        config);
}

// Reconstructs a path from a parent map (node -> parent). Start must map to itself or be absent.
template <typename T, typename Hash = std::hash<T>, typename Eq = std::equal_to<T>>
inline std::vector<T> ReconstructPath(const T& start, const T& goal,
                                      const std::unordered_map<T, T, Hash, Eq>& parent) {
    std::vector<T> rev;
    T cur = goal;
    for (;;) {
        rev.push_back(cur);
        if (Eq{}(cur, start)) break;
        auto it = parent.find(cur);
        if (it == parent.end()) {
            rev.clear();
            return rev;
        }
        cur = it->second;
    }
    std::reverse(rev.begin(), rev.end());
    return rev;
}

// Generic A* for arbitrary node types.
// - Heuristic(n) -> float (admissible/consistent recommended)
// - ForEachNeighbor(n, fn) calls fn(neighbor, edgeCost)
// - Hash/Eq identify nodes
// Returns path and total cost. Status is NotFound when goal is unreachable.
template <typename T, typename HeuristicFn, typename NeighborFn,
          typename Hash = std::hash<T>, typename Eq = std::equal_to<T>>
inline std::pair<PathStatus, std::pair<std::vector<T>, float>> FindPathAStarGeneric(
    const T& start, const T& goal,
    HeuristicFn&& heuristic,
    NeighborFn&& forEachNeighbor) {
    struct Rec {
        float g = std::numeric_limits<float>::infinity();
        bool closed = false;
    };
    struct Item {
        T pos;
        float f = 0.0f;
        float g = 0.0f;
    };
    struct Cmp {
        bool operator()(const Item& a, const Item& b) const {
            if (a.f != b.f) return a.f > b.f;
            return a.g < b.g;
        }
    };

    if (Eq{}(start, goal)) {
        return { PathStatus::Found, { std::vector<T>{ start }, 0.0f } };
    }

    std::unordered_map<T, Rec, Hash, Eq> recs;
    std::unordered_map<T, T, Hash, Eq> parent;
    std::priority_queue<Item, std::vector<Item>, Cmp> open;

    recs[start] = Rec{ 0.0f, false };
    parent[start] = start;
    open.push(Item{ start, heuristic(start), 0.0f });

    while (!open.empty()) {
        const Item cur = open.top();
        open.pop();

        auto it = recs.find(cur.pos);
        if (it == recs.end()) continue;
        if (it->second.closed) continue;
        if (cur.g != it->second.g) continue;

        it->second.closed = true;
        const float curG = it->second.g;

        if (Eq{}(cur.pos, goal)) {
            return { PathStatus::Found, { ReconstructPath<T, Hash, Eq>(start, goal, parent), curG } };
        }

        forEachNeighbor(cur.pos, [&](const T& next, float edgeCost) {
            if (edgeCost < 0.0f) return;
            const float tentativeG = curG + edgeCost;
            auto& nr = recs[next];
            if (nr.closed) return;
            if (tentativeG < nr.g) {
                nr.g = tentativeG;
                parent[next] = cur.pos;
                open.push(Item{ next, tentativeG + heuristic(next), tentativeG });
            }
        });
    }

    return { PathStatus::NotFound, { std::vector<T>{}, 0.0f } };
}

// Returns true if all cells on a grid line are walkable (Bresenham traversal).
// Uses a conservative cell traversal (includes cells touched by the line).
template <typename IsWalkableFn,
          typename = std::enable_if_t<std::is_invocable_r_v<bool, IsWalkableFn, int, int>>>
inline bool HasLineOfSightGrid(int width, int height, GridPos from, GridPos to, IsWalkableFn&& isWalkable) {
    if (!detail::InBounds(from.x, from.y, width, height) || !detail::InBounds(to.x, to.y, width, height)) return false;
    int x0 = from.x, y0 = from.y;
    const int x1 = to.x, y1 = to.y;
    const int dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    const int dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
    const int sx = (x0 < x1) ? 1 : -1;
    const int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    while (true) {
        if (!isWalkable(x0, y0)) return false;
        if (x0 == x1 && y0 == y1) return true;
        const int e2 = err * 2;
        const bool stepX = e2 > -dy;
        const bool stepY = e2 < dx;
        // Prevent diagonal corner cutting when moving diagonally.
        if (stepX && stepY) {
            const int nx = x0 + sx;
            const int ny = y0 + sy;
            if (!detail::InBounds(nx, y0, width, height) || !detail::InBounds(x0, ny, width, height)) return false;
            if (!isWalkable(nx, y0) || !isWalkable(x0, ny)) return false;
        }
        if (stepX) { err -= dy; x0 += sx; }
        if (stepY) { err += dx; y0 += sy; }
    }
}

template <typename IsWalkableFn,
          typename = std::enable_if_t<std::is_invocable_r_v<bool, IsWalkableFn, int, int>>>
inline std::vector<GridPos> SimplifyPathGrid(int width, int height, const std::vector<GridPos>& path,
                                             IsWalkableFn&& isWalkable) {
    if (path.size() <= 2) return path;
    std::vector<GridPos> out;
    out.reserve(path.size());
    size_t i = 0;
    out.push_back(path.front());
    while (i < path.size() - 1) {
        size_t best = i + 1;
        for (size_t j = path.size() - 1; j > i + 1; --j) {
            if (HasLineOfSightGrid(width, height, path[i], path[j], isWalkable)) {
                best = j;
                break;
            }
        }
        out.push_back(path[best]);
        i = best;
    }
    return out;
}

inline std::vector<GridPos> SimplifyPathGrid(int width, int height, const std::vector<GridPos>& path,
                                             const std::vector<uint8_t>& walkable) {
    if (width <= 0 || height <= 0 || walkable.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) return path;
    return SimplifyPathGrid(width, height, path, [&](int x, int y) -> bool {
        return walkable[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] != 0;
    });
}

// Dijkstra distance field from one or more source cells.
// Returns a flat row-major vector of costs (infinity = unreachable).
template <typename IsWalkableFn,
          typename = std::enable_if_t<std::is_invocable_r_v<bool, IsWalkableFn, int, int>>>
inline std::vector<float> BuildDijkstraMap(int width, int height,
                                           const std::vector<GridPos>& sources,
                                           IsWalkableFn&& isWalkable,
                                           const GridAStarConfig& config = GridAStarConfig{}) {
    const size_t n = (width > 0 && height > 0) ? static_cast<size_t>(width) * static_cast<size_t>(height) : 0;
    std::vector<float> dist(n, std::numeric_limits<float>::infinity());
    if (n == 0) return dist;

    struct Item { int x; int y; float d; };
    struct Cmp { bool operator()(const Item& a, const Item& b) const { return a.d > b.d; } };
    std::priority_queue<Item, std::vector<Item>, Cmp> pq;

    auto idx = [&](int x, int y) -> size_t { return static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x); };

    for (const auto& s : sources) {
        if (!detail::InBounds(s.x, s.y, width, height)) continue;
        if (!isWalkable(s.x, s.y)) continue;
        const size_t si = idx(s.x, s.y);
        if (dist[si] == 0.0f) continue;
        dist[si] = 0.0f;
        pq.push(Item{ s.x, s.y, 0.0f });
    }

    const int dirs4[4][2] = { {1,0}, {-1,0}, {0,1}, {0,-1} };
    const int dirs8[8][2] = { {1,0}, {-1,0}, {0,1}, {0,-1}, {1,1}, {1,-1}, {-1,1}, {-1,-1} };

    while (!pq.empty()) {
        const Item cur = pq.top();
        pq.pop();
        const size_t ci = idx(cur.x, cur.y);
        if (cur.d != dist[ci]) continue;

        const int dirCount = (config.neighbors == NeighborMode::EightWay) ? 8 : 4;
        for (int i = 0; i < dirCount; ++i) {
            const int dx = (config.neighbors == NeighborMode::EightWay) ? dirs8[i][0] : dirs4[i][0];
            const int dy = (config.neighbors == NeighborMode::EightWay) ? dirs8[i][1] : dirs4[i][1];
            const int nx = cur.x + dx;
            const int ny = cur.y + dy;
            if (!detail::InBounds(nx, ny, width, height)) continue;
            if (!isWalkable(nx, ny)) continue;
            const bool diagonal = (dx != 0 && dy != 0);
            if (diagonal && !config.allowDiagonalCornerCutting) {
                if (!isWalkable(cur.x + dx, cur.y) || !isWalkable(cur.x, cur.y + dy)) continue;
            }
            const float nd = cur.d + (diagonal ? config.diagonalCost : config.cardinalCost);
            const size_t ni = idx(nx, ny);
            if (nd < dist[ni]) {
                dist[ni] = nd;
                pq.push(Item{ nx, ny, nd });
            }
        }
    }

    return dist;
}

inline std::vector<float> BuildDijkstraMap(int width, int height,
                                           const std::vector<GridPos>& sources,
                                           const std::vector<uint8_t>& walkable,
                                           const GridAStarConfig& config = GridAStarConfig{}) {
    if (width <= 0 || height <= 0 || walkable.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        return std::vector<float>();
    }
    return BuildDijkstraMap(width, height, sources,
        [&](int x, int y) -> bool {
            return walkable[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] != 0;
        }, config);
}

// Returns the next step from `from` following the lowest-cost neighbor in a Dijkstra map.
// Returns false when `from` is not on a valid path to any source.
inline bool DijkstraNextStep(int width, int height, GridPos from,
                             const std::vector<float>& dist,
                             GridPos& outNext,
                             const GridAStarConfig& config = GridAStarConfig{}) {
    if (width <= 0 || height <= 0 || dist.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) return false;
    if (!detail::InBounds(from.x, from.y, width, height)) return false;
    auto idx = [&](int x, int y) -> size_t { return static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x); };
    const float cur = dist[idx(from.x, from.y)];
    if (!std::isfinite(cur)) return false;
    if (cur == 0.0f) { outNext = from; return true; }

    const int dirs4[4][2] = { {1,0}, {-1,0}, {0,1}, {0,-1} };
    const int dirs8[8][2] = { {1,0}, {-1,0}, {0,1}, {0,-1}, {1,1}, {1,-1}, {-1,1}, {-1,-1} };
    const int dirCount = (config.neighbors == NeighborMode::EightWay) ? 8 : 4;

    float best = cur;
    bool found = false;
    for (int i = 0; i < dirCount; ++i) {
        const int dx = (config.neighbors == NeighborMode::EightWay) ? dirs8[i][0] : dirs4[i][0];
        const int dy = (config.neighbors == NeighborMode::EightWay) ? dirs8[i][1] : dirs4[i][1];
        const int nx = from.x + dx;
        const int ny = from.y + dy;
        if (!detail::InBounds(nx, ny, width, height)) continue;
        const float d = dist[idx(nx, ny)];
        if (d < best) {
            best = d;
            outNext = GridPos{ nx, ny };
            found = true;
        }
    }
    return found;
}

// Jump Point Search (JPS) for uniform-cost grids. Faster than plain A* on open maps.
// Supports 4-way and 8-way movement; corner cutting is controlled by config.
template <typename IsWalkableFn,
          typename = std::enable_if_t<std::is_invocable_r_v<bool, IsWalkableFn, int, int>>>
inline PathResult FindPathJpsGrid(int width, int height, GridPos start, GridPos goal,
                                  IsWalkableFn&& isWalkable,
                                  const GridAStarConfig& config = GridAStarConfig{}) {
    PathResult result;
    if (width <= 0 || height <= 0) { result.status = PathStatus::InvalidInput; return result; }
    if (!detail::InBounds(start.x, start.y, width, height) || !detail::InBounds(goal.x, goal.y, width, height)) {
        result.status = PathStatus::InvalidInput; return result;
    }
    if (!isWalkable(start.x, start.y) || !isWalkable(goal.x, goal.y)) {
        result.status = PathStatus::NotFound; return result;
    }
    if (start == goal) {
        result.status = PathStatus::Found;
        result.points = { start };
        result.cost = 0.0f;
        result.visited = 1;
        return result;
    }

    auto walkable = [&](int x, int y) -> bool {
        return detail::InBounds(x, y, width, height) && isWalkable(x, y);
    };

    const auto heuristic = [&](const GridPos& p) -> float {
        if (config.neighbors == NeighborMode::EightWay) return HeuristicOctile(p, goal, config.cardinalCost, config.diagonalCost);
        return HeuristicManhattan(p, goal) * config.cardinalCost;
    };

    std::unordered_map<GridPos, detail::NodeRecord, GridPosHash> nodes;
    nodes.reserve(static_cast<size_t>(width * height) / 4 + 16);
    std::priority_queue<detail::OpenItem, std::vector<detail::OpenItem>, detail::OpenItemCompare> open;

    detail::NodeRecord startRec;
    startRec.g = 0.0f;
    nodes[start] = startRec;
    open.push(detail::OpenItem{ start, heuristic(start), 0.0f });

    auto jump = [&](int x, int y, int dx, int dy, GridPos& out) -> bool {
        while (true) {
            const int nx = x + dx;
            const int ny = y + dy;
            if (!walkable(nx, ny)) return false;
            if (dx != 0 && dy != 0 && !config.allowDiagonalCornerCutting) {
                if (!walkable(x + dx, y) || !walkable(x, y + dy)) return false;
            }
            if (nx == goal.x && ny == goal.y) { out = GridPos{nx, ny}; return true; }

            if (dx != 0 && dy != 0) {
                // Diagonal forced neighbors.
                if ((!walkable(x - dx, y) && walkable(x - dx, y + dy)) ||
                    (!walkable(x, y - dy) && walkable(x + dx, y - dy))) {
                    out = GridPos{nx, ny}; return true;
                }
                // Check horizontal/vertical jumps from diagonal step.
                // Horizontal probe:
                {
                    int jx = nx, jy = ny;
                    bool foundH = false;
                    while (true) {
                        const int jnx = jx + dx;
                        const int jny = jy;
                        if (!walkable(jnx, jny)) break;
                        if (dx != 0 && !config.allowDiagonalCornerCutting) { /* cardinal */ }
                        if (jnx == goal.x && jny == goal.y) { foundH = true; break; }
                        if ((!walkable(jx, jy + 1) && walkable(jnx, jy + 1)) ||
                            (!walkable(jx, jy - 1) && walkable(jnx, jy - 1))) { foundH = true; break; }
                        jx = jnx; jy = jny;
                    }
                    if (foundH) { out = GridPos{nx, ny}; return true; }
                }
                // Vertical probe:
                {
                    int jx = nx, jy = ny;
                    bool foundV = false;
                    while (true) {
                        const int jnx = jx;
                        const int jny = jy + dy;
                        if (!walkable(jnx, jny)) break;
                        if (jnx == goal.x && jny == goal.y) { foundV = true; break; }
                        if ((!walkable(jx + 1, jy) && walkable(jx + 1, jny)) ||
                            (!walkable(jx - 1, jy) && walkable(jx - 1, jny))) { foundV = true; break; }
                        jx = jnx; jy = jny;
                    }
                    if (foundV) { out = GridPos{nx, ny}; return true; }
                }
            } else {
                // Straight forced neighbors.
                if (dx != 0) {
                    if ((!walkable(x, y + 1) && walkable(nx, y + 1)) ||
                        (!walkable(x, y - 1) && walkable(nx, y - 1))) {
                        out = GridPos{nx, ny}; return true;
                    }
                } else {
                    if ((!walkable(x + 1, y) && walkable(x + 1, ny)) ||
                        (!walkable(x - 1, y) && walkable(x - 1, ny))) {
                        out = GridPos{nx, ny}; return true;
                    }
                }
            }
            x = nx; y = ny;
        }
    };

    auto addJump = [&](const GridPos& cur, int dx, int dy, float curG) {
        GridPos jp;
        if (!jump(cur.x, cur.y, dx, dy, jp)) return;
        const int ddx = jp.x - cur.x;
        const int ddy = jp.y - cur.y;
        const float dist = (dx != 0 && dy != 0)
            ? (HeuristicOctile(cur, jp, config.cardinalCost, config.diagonalCost))
            : (static_cast<float>((ddx > 0 ? ddx : -ddx) + (ddy > 0 ? ddy : -ddy)) * config.cardinalCost);
        const float tentativeG = curG + dist;
        auto& nr = nodes[jp];
        if (nr.closed) return;
        if (tentativeG < nr.g) {
            nr.g = tentativeG;
            nr.parent = cur;
            nr.hasParent = true;
            open.push(detail::OpenItem{ jp, tentativeG + heuristic(jp), tentativeG });
        }
    };

    while (!open.empty()) {
        const detail::OpenItem cur = open.top();
        open.pop();
        auto it = nodes.find(cur.pos);
        if (it == nodes.end()) continue;
        detail::NodeRecord& rec = it->second;
        if (rec.closed) continue;
        if (cur.g != rec.g) continue;
        rec.closed = true;
        ++result.visited;

        if (cur.pos == goal) {
            std::vector<GridPos> rev;
            GridPos p = cur.pos;
            for (;;) {
                rev.push_back(p);
                auto nit = nodes.find(p);
                if (nit == nodes.end() || !nit->second.hasParent) break;
                p = nit->second.parent;
            }
            std::reverse(rev.begin(), rev.end());
            result.status = PathStatus::Found;
            result.points = std::move(rev);
            result.cost = rec.g;
            return result;
        }

        const GridPos p = cur.pos;
        if (config.neighbors == NeighborMode::FourWay) {
            // For 4-way movement, fall back to regular neighbor expansion (JPS is primarily for 8-way).
            const int dirs4[4][2] = { {1,0},{-1,0},{0,1},{0,-1} };
            for (auto& d : dirs4) {
                const int nx = p.x + d[0];
                const int ny = p.y + d[1];
                if (!walkable(nx, ny)) continue;
                const float tentativeG = rec.g + config.cardinalCost;
                auto& nr = nodes[GridPos{nx, ny}];
                if (nr.closed) continue;
                if (tentativeG < nr.g) {
                    nr.g = tentativeG;
                    nr.parent = p;
                    nr.hasParent = true;
                    open.push(detail::OpenItem{ GridPos{nx, ny}, tentativeG + heuristic(GridPos{nx, ny}), tentativeG });
                }
            }
        } else {
            // 8-way
            if (!rec.hasParent) {
                const int dirs8[8][2] = { {1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1} };
                for (auto& d : dirs8) addJump(p, d[0], d[1], rec.g);
            } else {
                const int dx = (p.x - rec.parent.x);
                const int dy = (p.y - rec.parent.y);
                const int sdx = (dx > 0) - (dx < 0);
                const int sdy = (dy > 0) - (dy < 0);
                if (sdx != 0 && sdy != 0) {
                    // diagonal
                    if (walkable(p.x, p.y + sdy)) addJump(p, 0, sdy, rec.g);
                    if (walkable(p.x + sdx, p.y)) addJump(p, sdx, 0, rec.g);
                    if (walkable(p.x + sdx, p.y + sdy) && (config.allowDiagonalCornerCutting || (walkable(p.x + sdx, p.y) && walkable(p.x, p.y + sdy)))) {
                        addJump(p, sdx, sdy, rec.g);
                    }
                    if (!walkable(p.x - sdx, p.y) && walkable(p.x - sdx, p.y + sdy)) addJump(p, -sdx, sdy, rec.g);
                    if (!walkable(p.x, p.y - sdy) && walkable(p.x + sdx, p.y - sdy)) addJump(p, sdx, -sdy, rec.g);
                } else if (sdx != 0) {
                    if (walkable(p.x + sdx, p.y)) addJump(p, sdx, 0, rec.g);
                    if (!walkable(p.x - sdx, p.y + 1) && walkable(p.x, p.y + 1)) addJump(p, sdx, 1, rec.g);
                    if (!walkable(p.x - sdx, p.y - 1) && walkable(p.x, p.y - 1)) addJump(p, sdx, -1, rec.g);
                } else {
                    if (walkable(p.x, p.y + sdy)) addJump(p, 0, sdy, rec.g);
                    if (!walkable(p.x + 1, p.y - sdy) && walkable(p.x + 1, p.y)) addJump(p, 1, sdy, rec.g);
                    if (!walkable(p.x - 1, p.y - sdy) && walkable(p.x - 1, p.y)) addJump(p, -1, sdy, rec.g);
                }
            }
        }
    }

    result.status = PathStatus::NotFound;
    return result;
}

inline PathResult FindPathJpsGrid(int width, int height, GridPos start, GridPos goal,
                                  const std::vector<uint8_t>& walkable,
                                  const GridAStarConfig& config = GridAStarConfig{}) {
    if (width <= 0 || height <= 0 || walkable.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        PathResult bad; bad.status = PathStatus::InvalidInput; return bad;
    }
    return FindPathJpsGrid(width, height, start, goal,
        [&](int x, int y) -> bool {
            return walkable[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] != 0;
        }, config);

} // namespace lightfeather
