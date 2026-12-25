# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
versioning follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.11.0] - 2026-12-25

### Added
- Real DirectX 11 integration test covering 2D batch pixel output, full-batch rollover, growth/reuse, clipping, texture switches, resize and device re-creation.

### Changed
- Updated `lightfeather-renderer` to 1.10.0 with reusable 2D vertex batches, one-call capacity growth, stable mid-frame resize state and shutdown cleanup.
- `Renderer::Stats()` now exposes `capacityGrowths` and `batchOverflows` for profiler telemetry.

## [1.10.0] - 2026-12-25

### Added
- `LinearArena`: a monotonic, O(1) allocator using a reserved `VirtualAlloc` range with on-demand page commits, arbitrary power-of-two alignment, typed array allocation, validated rollback markers, reset generations, scoped markers, caller-owned buffers and allocation statistics.
- `Engine::FrameArena()` and `EngineConfig::frameArenaReserveBytes` / `frameArenaInitialCommitBytes`: a per-frame scratch arena lazily committed from a 64 MiB reservation and rewound at the start of every engine tick.
- Arena correctness tests for alignment, capacity, commit growth, decommit, markers and external storage, plus a reproducible allocation benchmark.

### Changed
- CMake package version and `Engine::Version()` updated to 1.10.0.

## [1.9.0] - 2026-12-25

### Added
- `JobSystem` with a fixed worker pool, per-worker double-ended queues and work stealing; the submitting caller participates in execution.
- `Submit`/`JobHandle` with captured exception propagation, `ParallelFor` range and count overloads, nested waits that help drain work, `WaitIdle`, bounded submission via `maxQueuedJobs`, and `ShutdownMode::Drain` / `CancelPending`.
- Lazy engine-owned pool via `Engine::Jobs()` and `EngineConfig::jobs`. The pool is drained before renderer teardown and recreated for a later `Run()`.
- Correctness/stress test and reproducible `ParallelFor` benchmark for the job system.

### Changed
- CMake package version and `Engine::Version()` updated to 1.9.0.

## [1.8.0] - 2026-12-25

### Added
- Up to four configurable point lights per 3D pass, with range attenuation, diffuse lighting and material specular highlights.

### Changed
- Updated lightfeather-renderer to 1.9.0.

## [1.7.0] - 2026-12-25

### Added
- Procedural sky/ground reflections for 3D materials, with per-material reflectivity and roughness controls and per-scene environment colors.

### Changed
- Updated lightfeather-renderer to 1.8.0.

## [1.6.1] - 2026-12-25

### Fixed
- Engine shutdown now destroys its window and unregisters its Win32 class after normal quit, `WantsQuit()`, and renderer initialization failure.
- Destroying the engine window stops the engine loop without leaving a queued `WM_QUIT` message for a later run.

## [1.6.0] - 2026-12-25

### Fixed
- Latency telemetry now measures rendering up to DXGI `Present` separately from the `Present` call. The legacy `renderMs` remains the combined duration.

### Changed
- Updated lightfeather-renderer to 1.7.0 for presentation timing callbacks.

## [1.5.0] - 2026-12-25

### Changed
- Updated lightfeather-renderer to 1.6.0 (fully lazy 3D init for 2D/3D independence).

## [1.4.0] - 2026-12-25

### Changed
- Updated lightfeather-renderer to 1.5.0 (instanced 3D mesh drawing for main and shadow passes).

## [1.3.0] - 2026-12-25

### Changed
- Updated lightfeather-renderer to 1.4.0 (material shading and render stats).

## [1.2.0] - 2026-12-25

### Changed
- Updated lightfeather-renderer to 1.3.0 (directional shadow mapping) and lightfeather-math to 1.1.0 (OrthographicOffCenterLH).

## [1.1.0] - 2026-12-25

### Added
- `Engine::SetPostProcess`, `SetPostProcessPreset` and `GetPostProcessPreset` forwarders to `lightfeather-renderer`, so games can configure post-processing without reaching into the renderer directly.
- Updated `lightfeather-renderer` submodule to `1.2.0` (indexed 3D mesh pipeline and post-processing chain).

## [1.0.0] - 2026-12-24

### Добавлено
- Ядро движка: Win32-окно, игровой цикл с таймером, интерфейс `IGame`, `EngineConfig`, `Engine::Run(IGame&)`.
- `LatencyContext` и `SetLowLatency`: маркеры кадра (input → simulation → present), статистика задержки и DXGI-пейсинг (waitable swap chain, 1 кадр в очереди) перед сэмплингом ввода.

### Изменено
- Все константы окна, цикла и задержки вынесены в именованные значения; `.gitmodules` дополнен полями `branch` для всех подсистем.
- Подмодули обновлены до релизов `v1.0.0`: `lightfeather-math`, `lightfeather-input`, `lightfeather-renderer`, `lightfeather-data`, `lightfeather-ui`.
- Единая версия `1.0.0` в `Engine::Version()`, CMake и документации.
