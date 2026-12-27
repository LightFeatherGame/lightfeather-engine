# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
versioning follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.16.0] - 2026-12-27

### Added
- CMake now defines `NOMINMAX` and `WIN32_LEAN_AND_MEAN` for MSVC builds.
- `JobSystem::SubmitAfter()` for dependency-ordered jobs: single dependency, multi-dependency (`std::vector` / `initializer_list`) and `WhenAll()` join helper; errors and cancellation propagate to dependent handles without running the task.
- `JobSystem::ParallelForAsync()`: asynchronous chunked parallel-for returning a `JobHandle`, with exception propagation and cancellation reporting.
- Waiting continuations now participate in `PendingJobs()`, `WaitIdle()` and `maxQueuedJobs` backpressure.
- Expanded job-system checks covering continuations, drain/backpressure, multi-dependency joins, async parallel-for guarantees/cancellation and a 5000-job failure-chain stress test.

### Changed
- Worker pool submissions use a shared dispatch lock, allowing concurrent producer threads to enqueue without serializing on one mutex.
- `ParallelFor` / `ParallelForAsync` chunks no longer allocate a `std::function` per chunk; the callback lives once in the batch and chunks carry range fields directly.
- Idle worker wakeups are skipped when no worker is sleeping; continuation completion uses a trampoline so long chains do not consume stack proportional to their length.
- Engine version/CMake updated to 1.16.0.

### Fixed
- `Shutdown(Drain)` and the destructor now drain accepted continuation jobs instead of cancelling them.
- `ParallelForAsync` no longer races on its completion handle while workers are finishing and always schedules chunks on workers when the pool has workers.
- Cancelled async parallel-for handles now report `IsCancelled() == true` and throw `JobCancelledError` from `Wait()`.
- Allocation failures in task enqueueing no longer leak pending-job counts; batch errors are fully published before the last chunk completes the batch.
- Queue storage is no longer freed while external waiters may still observe it after `Shutdown()`.
- The engine window procedure now uses `DefWindowProcW`; previously the generic `DefWindowProc` macro resolved to the ANSI variant in non-UNICODE builds and truncated wide window titles to their first character.
- Existing Windows tests no longer use `small` as a local variable name, which collided with the Win32 `small` macro under MSVC.

## [1.15.0] - 2026-12-26

### Added
- Engine time controls: `SetTimeScale()` / `TimeScale()` (scaled `DeltaTime()`, unscaled real frame time preserved) and `EngineConfig::timeScale`.
- Fixed timestep mode: `EngineConfig::fixedTimeStep` and `SetFixedTimeStep()` / `FixedTimeStep()`; when enabled, `Update()` runs with a fixed step and accumulator (capped to avoid spiral-of-death).
- Borderless fullscreen controls: `SetFullscreen()`, `IsFullscreen()`, `ToggleFullscreen()`; fullscreen requested before `Run()` is applied after window creation.
- Non-lazy subsystem accessors: `TryGetAudio()`, `TryGetJobSystem()`, `TryGetAssets()` (return `nullptr` when not created).
- `JobSystem::IsIdle()` convenience.
- New header-only library `deps/lightfeather-pathfinding` (v1.1.0): grid A*/JPS, Dijkstra distance field + flow-field step, grid LOS/path simplification, Manhattan/Euclidean/Octile heuristics, generic graph A*.

### Changed
- Engine version/CMake updated to 1.15.0.
- `RequestResize()` is ignored while borderless fullscreen is active (window follows monitor size).

## [1.14.5] - 2026-12-26

### Added
- `Engine::IsPaused()`, `SetPauseWhenMinimized()`, `SetPauseWhenUnfocused()`.

### Changed
- Updated `lightfeather-input` submodule to 1.5.1 (`ClearAllBindings`, collision-safe action timers, sequence serialization).
- Engine version/CMake updated to 1.14.5.

## [1.14.4] - 2026-12-26

### Added
- `Engine::RequestResize(width,height)` and `Engine::SetMaxDeltaTime()/MaxDeltaTime()` for runtime control.

### Changed
- Engine version/CMake updated to 1.14.4.

## [1.14.3] - 2026-12-26

### Added
- `AssetManager::IsLoading(AssetId)` and `AssetManager::WaitAll()` for simpler async-asset control flow.

### Changed
- Engine version/CMake updated to 1.14.3.

## [1.14.2] - 2026-12-26

### Fixed
- `CreateWindowAndDevice()` accepts `ERROR_CLASS_ALREADY_EXISTS` when reusing a window class name (stability for multiple engine runs in one process).

### Changed
- Engine version/CMake updated to 1.14.2.

## [1.14.1] - 2026-12-26

### Added
- `EngineConfig::pauseWhenMinimized` (default `true`) and `pauseWhenUnfocused` (default `false`) to avoid busy-looping and skip Update/Render while paused.

### Changed
- Engine version/CMake updated to 1.14.1.

## [1.14.0] - 2026-12-26

### Added
- Engine frame stats: `DeltaTime()`, `UnscaledDeltaTime()`, `TotalTime()`, `FrameCount()`, `FPS()` (smoothed).
- `EngineConfig::maxDeltaTime` (default 0.1s) for clamping large frame deltas.
- `Engine::SetWindowTitle()`, `Engine::RequestQuit()`, `Engine::Config()`.
- Window state: `Engine::IsFocused()`, `Engine::IsMinimized()`.

### Changed
- Engine version/CMake updated to 1.14.0.
- Updated `lightfeather-input` submodule to 1.4.0 (flat action timers/buffers, radial dead zone, timed vibration, binding helpers, action vectors, device-state queries).

## [1.13.0] - 2026-12-26

### Added
- Async `AssetManager` with worker-side file reads and decoding through `JobSystem`, main-thread texture/mesh/audio/DataStore commits, ready callbacks, blocking load helpers and hot `Reload()`.
- Asset types for raw bytes, LFRG/BMP/TGA textures (including TGA RLE and origin flags), CRC-checked LFMH meshes, WAV sounds through `Audio`, and DataStore binary/text/JSON configs.
- Shared cache entries with reference counting, zero-reference LRU eviction for CPU data under `maxCacheBytes`, explicit `UnloadUnused()`, read/write size limits and queue concurrency control.
- Lazy engine integration through `Engine::Assets()`, `EngineConfig::assets`, and a per-frame main-thread `Poll()` before `IGame::Update()`; assets shut down before audio, jobs and renderer.
- 190-check `lightfeather_asset_manager_test` covering async completion, callbacks, references, LRU, failures, reloads, every decoder, audio cleanup, lifecycle and shutdown.

### Changed
- CMake package and `Engine::Version()` updated to 1.13.0.

## [1.12.0] - 2026-12-26

### Added
- `Audio` subsystem with a lock-free realtime command queue, 1–256 voice mixer, priority stealing, interpolation/pitch/looping, fades, and cumulative `AudioStats`.
- Spatial audio: listener orientation, constant-power panning, inverse/linear/exponential distance rolloff, radial Doppler, spatial blend and per-voice occlusion low-pass filtering.
- Music/Sfx/Ui/Voice buses with gain/mute/solo ramps, master gain, stereo-linked soft-knee compressor with makeup and a soft safety limiter.
- Immutable float sound bank, memory/file WAV decoding for PCM 8/16/24/32, IEEE float 32/64 and `WAVE_FORMAT_EXTENSIBLE`, plus deferred sound destruction.
- Event-driven WASAPI shared-mode backend with device mix-format conversion, MMCSS `Pro Audio` thread priority, configurable 10–200 ms buffering and graceful operation without an audio endpoint.
- Deterministic `AudioBackend::Offline` renderer, 304-check audio test suite, live WASAPI smoke test and 64-voice spatial/compressor benchmark.

### Changed
- Added `EngineConfig::audio`, lazy `Engine::GetAudio()` / `HasAudio()` and automatic audio shutdown before renderer teardown.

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
