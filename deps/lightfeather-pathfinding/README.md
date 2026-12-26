# lightfeather-pathfinding
> **Version 1.1.0** · [CHANGELOG](CHANGELOG.md) · [License MIT](LICENSE)

Header-only pathfinding library for LightFeather Engine.

## Features
- Grid A* (`FindPathAStarGrid`) with 4-way / 8-way movement, configurable costs, optional diagonal corner-cutting.
- Jump Point Search (`FindPathJpsGrid`) for uniform-cost grids (8-way JPS, 4-way safe expansion) with path cost matching A*.
- Dijkstra map / distance field (`BuildDijkstraMap`) from one or multiple sources + `DijkstraNextStep` for flow-field style movement.
- Line-of-sight and path simplification (`HasLineOfSightGrid`, `SimplifyPathGrid`) for string-pulled paths.
- Heuristics: `HeuristicManhattan`, `HeuristicEuclidean`, `HeuristicOctile`.
- Generic A* (`FindPathAStarGeneric`) for arbitrary node types with custom neighbor/heuristic callbacks.
- `PathResult` with status, path points, total cost and visited-node count.

## Usage
```cpp
#include "lightfeather_pathfinding.h"

std::vector<uint8_t> map(width * height, 1);
map[y * width + x] = 0; // blocked

lightfeather::GridAStarConfig cfg;
cfg.neighbors = lightfeather::NeighborMode::EightWay;
auto r = lightfeather::FindPathAStarGrid(width, height, {0,0}, {10,10}, map, cfg);
if (r.Found()) {
    // r.points contains start..goal, r.cost is total path cost
}
```

## Build tests
```powershell
cmake -S . -B build -G "MinGW Makefiles" -DLIGHTFEATHER_PATHFINDING_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```
