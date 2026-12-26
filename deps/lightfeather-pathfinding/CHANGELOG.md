# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
versioning follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.1.0] - 2026-12-26

### Added
- `FindPathJpsGrid` (Jump Point Search) for uniform-cost grids, with iterative jump probes and correct forced-neighbor pruning.
- `BuildDijkstraMap` multi-source distance field and `DijkstraNextStep` for flow-field/gradient movement.
- `HasLineOfSightGrid` and `SimplifyPathGrid` for grid LOS checks and path string-pulling.

### Changed
- Version bumped to 1.1.0.

## [1.0.0] - 2026-12-26

### Added
- Header-only grid A* pathfinding (`FindPathAStarGrid`) with 4-way/8-way movement, diagonal corner-cutting control, and configurable step costs.
- Flat row-major walkable-map overload.
- Manhattan/Euclidean/Octile heuristics.
- Generic A* (`FindPathAStarGeneric`) for arbitrary graph node types.
- `PathResult` with status, reconstructed path, cost and visited-node count.
- CMake INTERFACE target and basic test suite.
