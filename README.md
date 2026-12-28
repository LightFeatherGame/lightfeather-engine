# LightFeather Engine
> **Версия 1.16.0** · [CHANGELOG](CHANGELOG.md) · [Лицензия MIT](LICENSE) · [Релизы](https://github.com/LightFeatherGame/lightfeather-engine/releases)

[![Build](https://github.com/LightFeatherGame/lightfeather-engine/actions/workflows/build.yml/badge.svg)](https://github.com/LightFeatherGame/lightfeather-engine/actions/workflows/build.yml)

Небольшая C++ / DirectX 11 библиотека-движок с модульной структурой. Движок не зависит от какой-либо конкретной игры: игра реализует интерфейс `lightfeather::IGame` и передаётся в `lightfeather::Engine::Run()`.

## Репозиторий и зависимости
Этот репозиторий содержит только ядро движка. Подсистемы вынесены в отдельные репозитории и подключены как **git submodules**:

- `deps/lightfeather-math` → [LightFeatherGame/lightfeather-math](https://github.com/LightFeatherGame/lightfeather-math) — `Vec2`, `Rect`, коллизии, рандом
- `deps/lightfeather-input` → [LightFeatherGame/lightfeather-input](https://github.com/LightFeatherGame/lightfeather-input) — клавиатура/мышь, action bindings, контексты/chords, настройки чувствительности, относительная мышь, текст, очередь событий, XInput геймпад
- `deps/lightfeather-renderer` → [LightFeatherGame/lightfeather-renderer](https://github.com/LightFeatherGame/lightfeather-renderer) — DirectX 11 рендер: переиспользуемый 2D-батчер с ростом буфера для больших вызовов, индексированные 3D-меши и постобработка
- `deps/lightfeather-data` → [LightFeatherGame/lightfeather-data](https://github.com/LightFeatherGame/lightfeather-data) — типизированное хранилище конфигов/сохранений (arena + CRC32C, бинарный и текстовый форматы)
- `deps/lightfeather-ui` → [LightFeatherGame/lightfeather-ui](https://github.com/LightFeatherGame/lightfeather-ui) — immediate-mode UI (виджеты, навигация, собственный векторный шрифт с AA, Canvas-абстракция)
- `deps/lightfeather-pathfinding` — header-only pathfinding: grid A*/JPS (4/8 направлений, corner-cutting, стоимости), Dijkstra-map/flow-field, LOS string-pulling, эвристики Manhattan/Euclidean/Octile, generic A* для произвольных графов

Клонирование со submodule'ами:
```powershell
git clone --recurse-submodules https://github.com/LightFeatherGame/lightfeather-engine.git
```

## Состав ядра
- `include/lightfeather_engine.h`, `src/lightfeather_engine.cpp` — окно Win32, игровой цикл, таймер, `IGame`, `Engine::Run(IGame&)`
- `include/lightfeather_jobs.h`, `src/lightfeather_jobs.cpp` — многопоточный планировщик задач: очереди на воркерах с краживанием работы, `ParallelFor`, `JobHandle`, вложенные ожидания без взаимной блокировки, отмена очередей и backpressure
- `include/lightfeather_memory.h`, `src/lightfeather_memory.cpp` — низкоуровневая `LinearArena` на зарезервированном диапазоне `VirtualAlloc`, коммит страниц по требованию, маркеры отката и статистика без блокировок
- `include/lightfeather_assets.h`, `src/lightfeather_assets.cpp` — асинхронный менеджер ресурсов: фоновое чтение/декодирование через `JobSystem`, main-thread commit, кэш с подсчётом ссылок и LRU, горячая перезагрузка, texture/mesh/sound/DataStore-загрузчики
- `include/lightfeather_audio.h`, `src/lightfeather_audio.cpp`, `src/lightfeather_audio_wav.cpp` — WASAPI-аудио, программный микшер, пространственный звук, шины, мастер-компрессор, лимитер и WAV-загрузчик
- `LatencyContext` / `Engine::SetLowLatency` — маркеры кадра (input → simulation → render submit → DXGI present), статистика задержки и Reflex-подобное пейсинг-ожидание swap chain перед сэмплингом ввода. `renderSubmitMs` заканчивается перед вызовом `Present`, `presentMs` измеряет сам вызов, а `renderMs` сохраняет комбинированное значение для существующих клиентов. Настоящий NVIDIA Reflex требует закрытого SDK от NVIDIA, но использует тот же DXGI-механизм (waitable swap chain + максимальная очередь кадров 1).
- `include/lightfeather_scene.h`, `src/lightfeather_scene.cpp` — игровая основа: `World` (сущности с проверкой поколения, иерархия трансформаций, плотные типизированные пулы компонентов, упорядоченные системы, `ParallelForEach`), `SceneCamera` / `CameraController` и мост `MeshRenderable` → `DrawWorld3D()`.
- `include/lightfeather_gameplay.h`, `src/lightfeather_gameplay.cpp` — игровые системы: `PhysicsSystem` (AABB-коллизии, разрешение по минимальной оси, триггеры) и `NavigationSystem` + `NavigationGrid` поверх `lightfeather-pathfinding`.
- `include/lightfeather_asset_bundle.h`, `src/lightfeather_asset_bundle.cpp`, `tools/pack/main.cpp` — пайплайн контента: бандлы LFBP, конвертеры в LFRG/LFMH/LFV3 и утилита `lightfeather_pack` (сборка по манифесту, проверка CRC32C, извлечение).

## Игровая основа (World / ECS)

`World` хранит сущности как пару «индекс + поколение» (`EntityId`), поэтому устаревший дескриптор никогда не указывает на переиспользованный слот. Каждая сущность имеет `TransformComponent` (позиция, Эйлеровы углы, масштаб, родитель); `WorldMatrix()` компонует матрицы от корня к листу. `Destroy()` удаляет всё поддерево и соответствующие компоненты из всех пулов.

Компоненты хранятся в `ComponentPool<T>` (плотный массив + разреженная карта, удаление заменой с последним): `Add<T>` / `Emplace<T>` / `Get<T>` / `Remove<T>` / `Pool<T>().ForEach(...)`. Для больших сцен доступны `World::Reserve(count)` и `ComponentPool<T>::Reserve(capacity)` (предварительное выделение слотов, пула трансформаций и плотных массивов). Системы регистрируются через `AddSystem(name, fn)` и запускаются в порядке регистрации `RunSystems(dt)`; `ParallelForEach<T>(jobs, grain, fn)` распределяет обновление компонентов по воркерам `JobSystem` (сам `World` при этом не изменять).

`SceneCamera` (/ `CameraController`) даёт перспективную камеру с WASD/QE, обзором мышью (включая относительный/raw режим `lightfeather-input`) и изменением скорости колёсиком. `MeshRenderable` связывает сущность с `AssetId` меша/текстуры, `Color` и `MaterialParams`; `DrawWorld3D(world, assets, renderer)` отрисовывает все видимые сущности между `Begin3D()` и `End3D()`. Проверка: `lightfeather_scene` (`tests/scene_test.cpp`).

## Физика и навигация

`PhysicsSystem::Step(world, dt)` интегрирует `VelocityComponent` в позиции `TransformComponent`, затем разрешает пересечения `AABBCollider` (с учётом масштаба сущности) сдвигом по минимальной оси проникновения и обнуляет скорость по этой оси. Broadphase — sort-and-sweep по X (`O(n log n + k)` вместо `O(n²)` по парам, раньше отсекаются непересекающиеся по X интервалы), поэтому тысячи разнесённых коллайдеров обрабатываются за доли миллисекунды (`lightfeather_physics_bench`). Статические тела (`isStatic = true`) не сдвигаются, для триггеров (`trigger = true`) вызывается `SetTriggerCallback()` без разрешения пересечения.

`NavigationGrid` задаёт сетку в плоскости XZ (`SetWalkable`, `CellToWorld`, `WorldToCell`, `FindPath` через `FindPathAStarGrid`). `NavigationSystem::Plan(world, entity, goal)` строит маршрут и записывает `NavigationAgent`, а `Update(world, dt)` выставляет `VelocityComponent` к следующей точке без перелёта через неё; при `loop = true` маршрут перестраивается по достижении цели. Регистрируйте системы в порядке `navigation` → `physics`, чтобы физика интегрировала и разрешала движение в том же кадре. Проверка: `lightfeather_gameplay` (`tests/gameplay_test.cpp`).

## Планировщик задач

Пул рабочих потоков создаётся лениво при первом вызове `Engine::Jobs()`, поэтому игры без параллельных задач не платят за потоки и очереди. Число воркеров и лимит одновременно принятых задач задаются в `EngineConfig::jobs` (`JobSystemConfig`). Вызывающий поток также участвует в исполнении работы.

```cpp
class UpdateSystem final : public lightfeather::IGame {
    void Initialize(lightfeather::Engine& engine) override {
        // 0 = автоматически: аппаратные потоки минус вызывающий, максимум 15.
        // engineConfig.jobs.maxQueuedJobs ограничивает число задач, если нужно backpressure.
        tasks = &engine.Jobs();
    }

    void Update(float dt, lightfeather::Input&) override {
        tasks->ParallelFor(positions.size(), size_t{ 2048 }, [&](size_t i) {
            positions[i] = Integrate(positions[i], dt); // каждый индекс обрабатывает один поток
        });

        lightfeather::JobHandle load = tasks->Submit([this]() { PrepareNextChunk(); });
        // Можно продолжать другой работой, а затем дождаться результата:
        load.Wait(); // исключение задачи будет переброшено здесь
    }

    lightfeather::JobSystem* tasks = nullptr;
};
```

- `ParallelFor(count, grain, fn)` и `ParallelFor(begin, end, grain, fn)` делят диапазон на задачи не меньше `grain`, балансируя их по числу потоков. Вызывающий поток исполняет часть работы сам. При исключении обработка новых фрагментов прекращается, а первое исключение перебрасывается после завершения уже запущенных фрагментов. `ParallelForAsync(...)` возвращает `JobHandle` сразу, не выполняя callback на вызывающем потоке (если в пуле есть воркеры), и поддерживает те же ошибки и отмену.
- `Submit(fn)` возвращает копируемый `JobHandle`. `Wait()` перебрасывает исключение задачи, `IsDone()` и `IsCancelled()` доступны без блокировки. Ожидание внутри задачи помогает исполнять очередь и поэтому не приводит к взаимной блокировке пула.
- `SubmitAfter(dependency, fn)` / `SubmitAfter({deps...}, fn)` и `WhenAll(deps)` строят цепочки и DAG-зависимости: задача запускается после успешного завершения зависимостей, а ошибка или отмена зависимости без запуска задачи передаётся зависимому handle. Ожидающие продолжения учитываются в `PendingJobs()`, `WaitIdle()` и лимите `maxQueuedJobs`.
- `Shutdown(ShutdownMode::Drain)` (и деструктор) завершает все принятые задачи, включая цепочки продолжений. `ShutdownMode::CancelPending` снимает ещё не начатые задачи и сообщает о них через `JobCancelledError` в `Wait()` или `ParallelFor()`. После остановки `Submit()`/`SubmitAfter()` возвращают невалидный handle, а `ParallelFor()` выбрасывает `JobCancelledError`. `Engine::Run()` сам выгружает пул до освобождения ресурсов рендерера.
- `PendingJobs()` и `WorkerCount()` подходят для телеметрии и профилировщика. Краживание работы и очереди не требуют аллокаций на исполнение задачи: узел очереди и состояние handle выделяются один раз при постановке. Постановка из нескольких потоков использует shared lock, а фрагменты `ParallelFor` не создают отдельный `std::function` на чанк; пробуждение воркеров пропускается, если никто не спит.

## Память и арена кадра

`LinearArena` — однопоточный арена-аллокатор для временных данных. Он резервирует непрерывный диапазон виртуальной памяти, а физические страницы коммитит только по мере роста. Выделение сводится к выравниванию смещения и проверке границ, поэтому не использует блокировки и не бросает исключения. Указатели не перемещаются до `Rewind()` или `Reset()`.

```cpp
class ScratchExample final : public lightfeather::IGame {
    void Initialize(lightfeather::Engine& engine) override { arena = &engine.FrameArena(); }

    void Update(float, lightfeather::Input&) override {
        // Арена уже очищена движком в начале этого кадра.
        auto* vertices = arena->AllocateArray<lightfeather::Vertex3D>(1024);
        if (vertices) {
            BuildTemporaryGeometry(vertices, 1024); // живёт до конца Render()
        }

        lightfeather::ScopedArenaMarker scratch(*arena);
        auto* path = arena->AllocateArray<lightfeather::Vec3>(256);
        if (path) FindPath(path, 256); // откатится при выходе из блока
    }

    void Render(lightfeather::Renderer&) override {
        // Указатели из Update всё ещё действительны.
    }

    lightfeather::LinearArena* arena = nullptr;
};
```

- `Engine::FrameArena()` автоматически вызывает `Reset()` перед `Update()` каждого тика. Память, выделенная в `Update()`, остаётся валидной в `Render()` этого кадра и становится невалидной до следующего `Update()`.
- `EngineConfig::frameArenaReserveBytes` (по умолчанию 64 МиБ) задаёт резерв адресного пространства, `frameArenaInitialCommitBytes` (64 КиБ) — стартовый коммит. При исчерпании арена возвращает `nullptr` без исключений. Размеры меняются и для отдельной арены в конструкторе `LinearArena`.
- `Allocate(bytes, alignment)` поддерживает выравнивание до любой степени двойки. `AllocateArray<T>(count)` одновременно проверяет переполнение размера. Нулевой размер, некорректное выравнивание и нехватка места возвращают `nullptr`, сохраняя текущее состояние арены.
- `Mark()` и `Rewind(marker)` реализуют вложенные временные области. Маркер содержит адрес основания и поколение, поэтому недействительный или устаревший после `Reset()` маркер отклоняется. `ScopedArenaMarker` откатывает состояние автоматически. `Reset(true)` деактивирует страницы и возвращает физическую память ОС.
- `Capacity()`, `Committed()`, `Used()`, `Remaining()`, `PeakUsed()`, `AllocationCount()` и `FailedAllocationCount()` доступны для профилировщика и бюджетов без дополнительных накладных расходов.
- `LinearArena` не потокобезопасна: один экземпляр должен использоваться одним потоком. Для параллельных временных буферов создайте отдельную арену на задачу или воркер. Конструктор `LinearArena(void* buffer, size_t size)` позволяет работать поверх уже выделенного буфера.
- `Reset()` и `Rewind()` не вызывают деструкторы. Для нетривиальных объектов уничтожьте их явно до отката либо используйте обычные контейнеры.

## Асинхронные ресурсы

`Engine::Assets()` лениво создаёт `AssetManager` поверх принадлежащих движку `JobSystem`, `Renderer` и (только при первом звуковом ресурсе) `Audio`. Файлы читаются и декодируются воркерами, а GPU-текстуры, меши, звуковые банки и `DataStore` создаются в главном потоке. `Engine` вызывает `Poll()` перед `IGame::Update()`, поэтому ресурс, завершённый к началу кадра, уже доступен игре; готовые callback-и также исполняются в главном потоке.

```cpp
class LevelAssets final : public lightfeather::IGame {
    void Initialize(lightfeather::Engine& engine) override {
        assets = &engine.Assets();
        // Относительный путь к файлу. Повторный Load с тем же (типом, путём)
        // вернёт тот же AssetId и увеличит счётчик ссылок.
        textureAsset = assets->Load(lightfeather::AssetType::Texture, "assets/hero.tga",
            [](lightfeather::AssetId id, bool ok) {
                // Вызывается из Poll() в основном потоке после commit.
                if (ok) LogLoaded(id);
            });
        meshAsset = assets->Load(lightfeather::AssetType::Mesh, "assets/hero.lfmesh");
        rawAsset = assets->LoadMemory(lightfeather::AssetType::Bytes, "generated-map",
                                     GenerateMapBytes());
    }

    void Update(float, lightfeather::Input&) override {
        if (drawn || !assets->IsReady(textureAsset) || !assets->IsReady(meshAsset)) return;
        // GetTexture/GetMesh/GetBytes... валидны только в состоянии Ready.
        DrawHero(assets->GetMesh(meshAsset), assets->GetTexture(textureAsset));
        drawn = true;
    }

    lightfeather::AssetManager* assets = nullptr;
    lightfeather::AssetId textureAsset = 0;
    lightfeather::AssetId meshAsset = 0;
    lightfeather::AssetId rawAsset = 0;
    bool drawn = false;
};
```

- **Типы:** `Bytes`, `Texture` (LFRG, BMP, 24/32-битный TGA включая RLE, а также PNG/JPG/GIF/TIFF через WIC), `Mesh` (LFMH и OBJ), `Sound` (WAV), `Data` (бинарный/текстовый/JSON `DataStore`), `VolumeTexture` (3D RGBA8, LFV3), `Shader` (HLSL-исходник или DXBC/CSO). TGA не имеет сигнатуры, поэтому для него нужен путь с расширением `.tga`/`.icb`/`.vda`; LFRG/BMP определяются по сигнатуре, WIC-форматы — по декодеру.

- **Кэш и ссылки:** первая загрузка и каждый cache hit владеют одной ссылкой. `Release()` освобождает её, а завершённая запись без ссылок остаётся в кэше до `UnloadUnused()` или LRU-вытеснения. `AssetConfig::maxCacheBytes` ограничивает байты `Bytes`/`Data`, `maxFileBytes` защищает от слишком больших файлов, `maxConcurrentLoads` ограничивает число одновременных фоновых задач. Занятые ссылками записи не вытесняются и могут временно превышать бюджет. GPU-текстуры, меши и volume-текстуры остаются во владении `Renderer` до его `Shutdown()`; звуковые банки освобождаются при вытеснении.

- **Состояние и ошибки:** `State()`, `Info()`, `LastError()`, `Stats()` и типизированные getter-ы потокобезопасны относительно фонового декодирования. `WaitUntil()`/`LoadBlocking()` подходят для экранов загрузки и тестов. `Reload()` перечитывает файл под тем же `AssetId` (при ошибке запись становится `Failed` без старых данных; следующая успешная перезагрузка восстанавливает её). Память, зарегистрированная через `LoadMemory()`, не перезагружается.

- **Форматы и API:** LFRG/LFMH/LFV3 — little-endian контейнеры с проверкой размеров/границ (и CRC32C для мешей). `EncodeTextureRGBA()`, `EncodeMesh()`, `EncodeVolumeRGBA()` создают валидные payload-ы для инструментов/тестов; `DecodeTextureImage()`, `DecodeObj()`, `DecodeMeshData()`, `DecodeVolumeImage()` используют те же декодеры, что и `Load()`. Удобные загрузчики: `LoadBytes/LoadTexture/LoadModel(LoadMesh)/LoadSound/LoadData/LoadVolumeTexture/LoadShader`; `AssetManager::CompileShader()` компилирует HLSL-исходник из `ShaderData`. Подробная спецификация дескрипторов и форматов (включая LFBP): [docs/ASSET_FORMATS.md](docs/ASSET_FORMATS.md). `lightfeather_asset_manager_test` покрывает загрузку/декодирование, callback-ы, ссылки, LRU, ошибки, reload, звук и shutdown.

## Пайплайн контента (LFBP)

`include/lightfeather_asset_bundle.h` / `src/lightfeather_asset_bundle.cpp` упаковывают ассеты в контейнер **LFBP v1** (заголовок + CRC32C-таблица `(type, key, offset, size, crc32c)` + сырые payload-ы). Payload-ы остаются в родных форматах `AssetManager` (LFRG, LFMH, LFV3, WAV, DataStore, HLSL, байты), поэтому после `DecodeBundle()` их можно передавать напрямую в `LoadMemory()` без повторного кодирования.

Манифест — строки `ключ | тип | исходник [| конвертер]` (комментарии `#` и пустые строки игнорируются), пути исходников — относительно каталога манифеста:

```text
# пример манифеста
checker | texture | raw/checker.rgba | rgba2d 64 64
cube    | mesh    | raw/cube.obj     | obj
swatch  | texture | raw/swatch.png   | image
fog     | volume  | raw/fog.rgba     | rgba3d 16 16 8
notes   | bytes   | raw/notes.txt
```

Конвертеры: `obj` (OBJ → LFMH), `image` (PNG/JPG/BMP/TGA/WIC → LFRG), `rgba2d W H` (сырые RGBA8 → LFRG), `rgba3d W H D` (сырые воксели → LFV3); без конвертера файл копируется как есть. Типы: `bytes`, `texture`, `mesh`, `sound`, `data`, `volume`, `shader`.

Утилита `lightfeather_pack` (собирается по умолчанию, `LIGHTFEATHER_ENGINE_BUILD_TOOLS=ON`):

```powershell
lightfeather_pack build manifest.txt scene.lfbp
lightfeather_pack verify scene.lfbp
lightfeather_pack extract scene.lfbp out_dir
lightfeather_pack convert raw/swatch.png swatch.lfrg image
```

Проверка формата, конвертеров и обработки повреждённых бандлов: `lightfeather_asset_bundle` (`tests/asset_bundle_test.cpp`).

## Звук и микшер

Аудиоподсистема создаётся лениво через `Engine::GetAudio()` с параметрами из `EngineConfig::audio`. В live-режиме она открывает default WASAPI render endpoint в shared режиме с событийной отдачей буфера, MMCSS-классом `Pro Audio` и конвертацией в формат микшера устройства. Если аудиоустройство недоступно, `Audio::IsReady()` остаётся `false`, а игра продолжает работать. Для детерминированных тестов, записи и оффлайн-рендера доступен `AudioBackend::Offline` и `RenderOffline()`.

```cpp
class SoundExample final : public lightfeather::IGame {
    void Initialize(lightfeather::Engine& engine) override {
        // EngineConfig::audio задаётся до Engine::Run(): backend, bufferDurationMs, masterGain.
        audio = &engine.GetAudio();
        footstep = audio->LoadWav("assets/footstep.wav");
        audio->SetBusGain(lightfeather::AudioBus::Sfx, 0.85f);
    }

    void Update(float, lightfeather::Input&) override {
        lightfeather::AudioListener listener;
        listener.position = cameraPosition;
        listener.forward = cameraForward;
        listener.up = { 0.0f, 1.0f, 0.0f };
        audio->SetListener(listener);

        lightfeather::AudioPlaybackParams params;
        params.gain = 0.7f;
        params.minDistance = 1.0f;
        params.maxDistance = 40.0f;
        params.loop = true;
        engineVoice = audio->PlaySpatial(footstep, emitterPosition, params);

        lightfeather::AudioVoiceUpdate update;
        update.fields = lightfeather::AudioVoiceUpdate::Position |
                        lightfeather::AudioVoiceUpdate::Velocity;
        update.position = emitterPosition;
        update.velocity = emitterVelocity;
        audio->UpdateVoice(engineVoice, update);
    }

    lightfeather::Audio* audio = nullptr;
    lightfeather::SoundId footstep = lightfeather::Audio::InvalidSound;
    lightfeather::VoiceId engineVoice = lightfeather::Audio::InvalidVoice;
};
```

- **Звуковой банк:** `CreateSound()` копирует interleaved float PCM. `LoadWav()` / `LoadWavMemory()` декодируют PCM 8/16/24/32, IEEE float 32/64 и `WAVE_FORMAT_EXTENSIBLE`; поддерживаются `std::string`, `std::wstring` и буфер в памяти. Удаление звука отложено до подтверждения аудиопотоком, поэтому активные голоса не получают dangling pointer.
- **Realtime-ядро:** команды передаются через фиксированную lock-free SPSC-очередь. Аудиопоток не выделяет память и не берёт mutex, использует предвыделенные голоса и буферы, denormal guard, короткие click-free рампы для шин/мастера и мягкий limiter (`0.95…1.0`). Переполнение очереди и потери голосов видны в `AudioStats`.
- **Голоса:** до 256 активных голосов, приоритетное вытеснение самых старых низкоприоритетных источников, циклы, линейная интерполяция с независимым sample rate, pitch, громкость, панорама, fade-in и fade-out.
- **Пространственный звук:** слушатель с `position/forward/up/velocity/worldScale`, constant-power панорамирование, режимы затухания `InverseDistance`, `Linear`, `Exponential` и `None`, `minDistance/maxDistance/rolloff`, радиальный Doppler и однополюсный occlusion-фильтр до 500 Гц.
- **Микшер:** шины `Music`, `Sfx`, `Ui`, `Voice` с gain/mute/solo и мастер-шина `Master`. Общий stereo-linked компрессор поддерживает threshold, ratio, attack, release, soft knee и makeup; limiter защищает выход от перегрузки.
- **Телеметрия:** `AudioStats` содержит active voices, rendered frames, dropped commands/voices, stolen voices, limited samples, peak/RMS и gain reduction компрессора. `AudioConfig::bufferDurationMs` задаёт целевой буфер WASAPI (10–200 мс, по умолчанию 20 мс).
- **Проверки:** `lightfeather_audio_test` покрывает 2D/stereo микс, шины, приоритеты, spatial panning/rolloff/listener, pitch/loop/occlusion, fades, компрессор, limiter, WAV PCM/float/extensible и реальный WASAPI smoke-test. `lightfeather_audio_bench` измеряет 64-голосный spatial-микс с компрессором.

## Проверка рендерера
`-DLIGHTFEATHER_ENGINE_BUILD_TESTS=ON` включает `lightfeather_renderer_batch_test`: он создаёт реальное DX11-устройство, читает пиксели back buffer и проверяет полный батч, переполнение без реаллокации, рост под одиночный большой `DrawTexturedRects`, scissor, смену текстур, resize и повторную инициализацию. Счётчики `RenderStats::capacityGrowths` и `batchOverflows` доступны в HUD профилировщика.

## Константы по умолчанию
- `EngineConfig::kDefaultWidth` / `kDefaultHeight` (960×720), `kDefaultWindowTitle`, `kDefaultWindowClass` — параметры окна по умолчанию; `Engine` инициализирует размер клиентской области из `EngineConfig` (единственный источник значений).
- `EngineConfig::timeScale` (1.0) масштабирует `DeltaTime()`; `UnscaledDeltaTime()` остаётся реальным временем кадра. `EngineConfig::fixedTimeStep` (0 = переменный шаг) включает фиксированный шаг симуляции с аккумулятором (до 8 шагов за кадр, защита от spiral-of-death).
- В `src/lightfeather_engine.cpp` вынесены константы игрового цикла и задержки: HID usage сырой мыши, перевод тиков `QueryPerformanceCounter` в мс, альфа EMA для средних frame/latency, границы `dt`, число кадров в очереди DXGI для обычного и низколатентного режимов.

## Окно и время
- `SetFullscreen()` / `ToggleFullscreen()` переключают borderless fullscreen (монитор текущего окна). Состояние можно задать до `Run()`.
- `TryGetAudio()`, `TryGetJobSystem()`, `TryGetAssets()` возвращают `nullptr`, если подсистема ещё не создавалась (в отличие от ленивых `Get*()`/`Jobs()`/`Assets()`).
- `JobSystem::IsIdle()` сообщает, что очередь и выполняемые задачи пусты.

## Минимальная 3D-сцена и отладочный HUD

`examples/minimal_3d/main.cpp` — минимальная запускаемая сцена на публичном API движка: процедурные LFRG-текстура и LFMH-куб загружаются через `AssetManager::LoadMemory()`, затем рендерятся 3D-проход с направленным и точечным светом (три экземпляра меша), 2D-квадрат с текстурой и HUD телеметрии. Управление: `Esc` — выход, `F3` — показать/скрыть HUD. Флаг `--smoke` завершает работу автоматически примерно через 90 кадров и зарегистрирован в CTest как `lightfeather_minimal_3d_smoke`.

`include/lightfeather_debug_overlay.h` (`DebugOverlay`) — переиспользуемый HUD поверх `lightfeather-ui` (`RendererCanvas` + шрифт DirectWrite): FPS, время кадра/CPU/задержки, счётчики рендерера, воркеры и очередь `JobSystem`, статистика `AssetManager` и пользовательские строки. Создавайте его в `IGame::Initialize()`, вызывайте `Update(input)` в `IGame::Update()` и `Render()` в конце `IGame::Render()`. По умолчанию видимость переключает `F3` (`kDefaultToggleKey`, можно заменить или отключить, передав `0`). Пример использует `World`, `SceneCamera`, `CameraController`, `DrawWorld3D()`, `PhysicsSystem` и `NavigationSystem` (спутник обходит препятствие по A*): `Esc` — выход, левая кнопка мыши — захват мыши, `WASD`/`Q`/`E` — перемещение камеры, колёсико — скорость, `F3` — HUD.

## Сборка (CMake)
```powershell
cmake -S . -B build -G "MinGW Makefiles" -DLIGHTFEATHER_ENGINE_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Примеры (`LIGHTFEATHER_ENGINE_BUILD_EXAMPLES=ON`) и инструменты (`LIGHTFEATHER_ENGINE_BUILD_TOOLS=ON`) собираются по умолчанию, интеграционные тесты — через `LIGHTFEATHER_ENGINE_BUILD_TESTS=ON` (вместе с бенчмарками, включая `lightfeather_physics_bench`). Готовый пример запускается как `lightfeather_minimal_3d` (или `./lightfeather_minimal_3d` в MinGW).

Для локальной проверки всех конфигураций есть `run_tests.bat` (поддерживает `CMAKE_GENERATOR`, `CMAKE_BUILD_CONFIG`, `CMAKE_CONFIGURE_ARGS`, `CMAKE_BUILD_ARGS`, `CTEST_ARGS`); CI (.github/workflows/build.yml) собирает и тестирует проекты в матрице **MinGW Makefiles** и **MSVC / Visual Studio 17 2022**.

Использование см. в репозитории игры [LightFeatherGame/hunters-and-ducks](https://github.com/LightFeatherGame/hunters-and-ducks).

## 2D и 3D независимость
Рендер (в `deps/lightfeather-renderer`) поддерживает 2D- и 3D-игры независимо:
- 2D-игра использует только `BeginFrame` / `DrawRect` / `DrawTextured*` / `EndFrame`. 3D-ресурсы (шейдеры 3D, depth/stencil view, offscreen/post targets, shadow) создаются лениво при первом вызове `Begin3D`, поэтому неудачная/отсутствующая инициализация 3D не мешает 2D-игре.
- 3D-игра обязан вызвать `Begin3D` / `DrawMesh` / `End3D` (и `BeginShadowPass`/`EndShadowPass` для теней); 2D-доступ после `End3D` восстанавливается автоматически.
- Post-процессинг включается через `SetPostProcess` и создаётся лениво при первом 3D-кадре, если включён.
