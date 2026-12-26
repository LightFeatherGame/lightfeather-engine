#include "lightfeather_pathfinding.h"
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace lightfeather;

namespace {
int g_failures = 0;

void Check(bool ok, const char* name) {
    if (!ok) {
        std::cerr << "FAIL: " << name << "\n";
        ++g_failures;
    }
}

bool Near(float a, float b, float eps = 0.001f) {
    return std::fabs(a - b) <= eps;
}

void TestStraightPath4Way() {
    const int w = 5, h = 3;
    std::vector<uint8_t> map(w * h, 1);
    GridAStarConfig cfg;
    cfg.neighbors = NeighborMode::FourWay;
    const auto r = FindPathAStarGrid(w, h, {0, 1}, {4, 1}, map, cfg);
    Check(r.Found(), "4-way path found");
    Check(r.points.size() == 5, "4-way path length");
    Check(r.points.front() == GridPos{0, 1}, "4-way start");
    Check(r.points.back() == GridPos{4, 1}, "4-way goal");
    Check(Near(r.cost, 4.0f), "4-way cost");
}

void TestDiagonal8Way() {
    const int w = 5, h = 5;
    std::vector<uint8_t> map(w * h, 1);
    GridAStarConfig cfg;
    cfg.neighbors = NeighborMode::EightWay;
    const auto r = FindPathAStarGrid(w, h, {0, 0}, {4, 4}, map, cfg);
    Check(r.Found(), "8-way path found");
    Check(r.points.front() == GridPos{0, 0}, "8-way start");
    Check(r.points.back() == GridPos{4, 4}, "8-way goal");
    Check(r.points.size() == 5, "8-way diagonal length");
    Check(Near(r.cost, 4.0f * cfg.diagonalCost), "8-way diagonal cost");
}

void TestBlocked() {
    const int w = 5, h = 3;
    std::vector<uint8_t> map(w * h, 1);
    // vertical wall
    for (int y = 0; y < h; ++y) map[y * w + 2] = 0;
    const auto r = FindPathAStarGrid(w, h, {0, 1}, {4, 1}, map);
    Check(!r.Found(), "blocked path not found");
    Check(r.status == PathStatus::NotFound, "blocked status");
}

void TestCornerCutting() {
    const int w = 3, h = 3;
    std::vector<uint8_t> map(w * h, 1);
    // Block orthogonal neighbors around the diagonal step (0,0)->(1,1)
    map[0 * w + 1] = 0; // (1,0)
    map[1 * w + 0] = 0; // (0,1)

    GridAStarConfig noCut;
    noCut.neighbors = NeighborMode::EightWay;
    noCut.allowDiagonalCornerCutting = false;
    const auto blocked = FindPathAStarGrid(w, h, {0, 0}, {2, 2}, map, noCut);
    Check(!blocked.Found(), "corner cutting blocked");

    GridAStarConfig cut = noCut;
    cut.allowDiagonalCornerCutting = true;
    const auto allowed = FindPathAStarGrid(w, h, {0, 0}, {2, 2}, map, cut);
    // Still not found because (1,0) and (0,1) are blocked as destinations too; path must go around differently.
    // But the diagonal move from (0,0) to (1,1) is itself blocked by isWalkable? (1,1) is walkable.
    // With corner cutting allowed, step (0,0)->(1,1) is legal even if orthogonals blocked.
    Check(allowed.Found(), "corner cutting allowed finds path");
    if (allowed.Found()) {
        Check(allowed.points.front() == GridPos{0, 0} && allowed.points.back() == GridPos{2, 2}, "corner cutting endpoints");
    }
}

void TestStartGoalAndInvalid() {
    const int w = 4, h = 4;
    std::vector<uint8_t> map(w * h, 1);
    const auto same = FindPathAStarGrid(w, h, {2, 2}, {2, 2}, map);
    Check(same.Found() && same.points.size() == 1 && Near(same.cost, 0.0f), "start==goal");

    const auto oob = FindPathAStarGrid(w, h, {-1, 0}, {3, 3}, map);
    Check(oob.status == PathStatus::InvalidInput, "out of bounds");

    const auto badMap = FindPathAStarGrid(w, h, {0, 0}, {1, 1}, std::vector<uint8_t>(3, 1));
    Check(badMap.status == PathStatus::InvalidInput, "bad map size");

    map[0] = 0;
    const auto blockedStart = FindPathAStarGrid(w, h, {0, 0}, {1, 1}, map);
    Check(blockedStart.status == PathStatus::NotFound, "blocked start");
}


void TestGenericSimple() {
    const auto r = FindPathAStarGeneric<int>(
        0, 3,
        [](int) { return 0.0f; },
        [](int n, auto&& emit) {
            switch (n) {
            case 0: emit(1, 1.0f); emit(2, 4.0f); break;
            case 1: emit(2, 2.0f); emit(3, 5.0f); break;
            case 2: emit(3, 1.0f); break;
            default: break;
            }
        });
    Check(r.first == PathStatus::Found, "generic found");
    Check(r.second.second == 4.0f, "generic cost");
    Check(r.second.first.size() == 4, "generic path length");
    Check(r.second.first.front() == 0 && r.second.first.back() == 3, "generic endpoints");
}

void TestJps() {
    const int w = 20, h = 10;
    std::vector<uint8_t> map(w * h, 1);
    // wall with a gap
    for (int y = 0; y < 9; ++y) map[y * w + 10] = 0;
    GridAStarConfig cfg;
    cfg.neighbors = NeighborMode::EightWay;

    const auto astar = FindPathAStarGrid(w, h, {0, 0}, {19, 0}, map, cfg);
    const auto jps = FindPathJpsGrid(w, h, {0, 0}, {19, 0}, map, cfg);
    Check(astar.Found(), "A* found around wall");
    Check(jps.Found(), "JPS found around wall");
    Check(jps.points.front() == GridPos{0, 0} && jps.points.back() == GridPos{19, 0}, "JPS endpoints");
    Check(Near(jps.cost, astar.cost, 0.01f), "JPS cost matches A*");

    // blocked
    std::vector<uint8_t> blocked(w * h, 1);
    for (int y = 0; y < h; ++y) blocked[y * w + 10] = 0;
    const auto jpsBlocked = FindPathJpsGrid(w, h, {0, 0}, {19, 0}, blocked, cfg);
    Check(!jpsBlocked.Found(), "JPS blocked");

    // empty map direct diagonal
    std::vector<uint8_t> empty(w * h, 1);
    const auto jpsDiag = FindPathJpsGrid(w, h, {0, 0}, {5, 5}, empty, cfg);
    Check(jpsDiag.Found(), "JPS diagonal found");
    Check(Near(jpsDiag.cost, 5.0f * cfg.diagonalCost, 0.01f), "JPS diagonal cost");
}

void TestDijkstraAndLOS() {
    const int w = 10, h = 10;
    std::vector<uint8_t> map(w * h, 1);
    for (int y = 0; y < 9; ++y) map[y * w + 5] = 0; // wall with gap at y=9

    GridAStarConfig cfg;
    cfg.neighbors = NeighborMode::FourWay;
    const auto dist = BuildDijkstraMap(w, h, std::vector<GridPos>{ {9, 9} }, map, cfg);
    Check(dist.size() == (size_t)w * h, "dijkstra size");
    Check(dist[9 * w + 9] == 0.0f, "dijkstra source zero");
    Check(std::isfinite(dist[0 * w + 0]), "dijkstra reachable");
    Check(dist[0 * w + 0] > dist[0 * w + 9], "dijkstra monotonic-ish");

    GridPos next;
    Check(DijkstraNextStep(w, h, {0, 0}, dist, next, cfg), "dijkstra next step exists");
    Check(dist[next.y * w + next.x] < dist[0], "dijkstra next step reduces cost");

    // LOS / simplify
    std::vector<uint8_t> open(w * h, 1);
    Check(HasLineOfSightGrid(w, h, {0,0}, {9,9}, [&](int x,int y){ return open[y*w+x]!=0; }), "LOS open");
    std::vector<uint8_t> wall(w * h, 1);
    wall[5 * w + 5] = 0;
    Check(!HasLineOfSightGrid(w, h, {0,5}, {9,5}, [&](int x,int y){ return wall[y*w+x]!=0; }), "LOS blocked");

    const auto astar = FindPathAStarGrid(w, h, {0,0}, {9,0}, open, cfg);
    const auto simplified = SimplifyPathGrid(w, h, astar.points, open);
    Check(!simplified.empty(), "simplified not empty");
    Check(simplified.front() == GridPos{0,0} && simplified.back() == GridPos{9,0}, "simplified endpoints");
    Check(simplified.size() <= astar.points.size(), "simplified not longer");
    Check(simplified.size() == 2, "straight line simplifies to endpoints");
}

} // namespace

int main() {
    TestStraightPath4Way();
    TestDiagonal8Way();
    TestBlocked();
    TestCornerCutting();
    TestStartGoalAndInvalid();
    TestGenericSimple();
    TestJps();
    TestDijkstraAndLOS();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "lightfeather_pathfinding_test: all checks passed\n";
    return 0;
}
