# LightFeather Engine
> **Версия 1.6.1** · [CHANGELOG](CHANGELOG.md) · [Лицензия MIT](LICENSE) · [Релизы](https://github.com/LightFeatherGame/lightfeather-engine/releases)

[![Build](https://github.com/LightFeatherGame/lightfeather-engine/actions/workflows/build.yml/badge.svg)](https://github.com/LightFeatherGame/lightfeather-engine/actions/workflows/build.yml)

Небольшая C++ / DirectX 11 библиотека-движок с модульной структурой. Движок не зависит от какой-либо конкретной игры: игра реализует интерфейс `lightfeather::IGame` и передаётся в `lightfeather::Engine::Run()`.

## Репозиторий и зависимости
Этот репозиторий содержит только ядро движка. Подсистемы вынесены в отдельные репозитории и подключены как **git submodules**:

- `deps/lightfeather-math` → [LightFeatherGame/lightfeather-math](https://github.com/LightFeatherGame/lightfeather-math) — `Vec2`, `Rect`, коллизии, рандом
- `deps/lightfeather-input` → [LightFeatherGame/lightfeather-input](https://github.com/LightFeatherGame/lightfeather-input) — клавиатура/мышь, action bindings, контексты/chords, настройки чувствительности, относительная мышь, текст, очередь событий, XInput геймпад
- `deps/lightfeather-renderer` → [LightFeatherGame/lightfeather-renderer](https://github.com/LightFeatherGame/lightfeather-renderer) — DirectX 11 рендер: 2D-батчинг, индексированные 3D-меши и постобработка
- `deps/lightfeather-data` → [LightFeatherGame/lightfeather-data](https://github.com/LightFeatherGame/lightfeather-data) — типизированное хранилище конфигов/сохранений (arena + CRC32C, бинарный и текстовый форматы)
- `deps/lightfeather-ui` → [LightFeatherGame/lightfeather-ui](https://github.com/LightFeatherGame/lightfeather-ui) — immediate-mode UI (виджеты, навигация, собственный векторный шрифт с AA, Canvas-абстракция)

Клонирование со submodule'ами:
```powershell
git clone --recurse-submodules https://github.com/LightFeatherGame/lightfeather-engine.git
```

## Состав ядра
- `include/lightfeather_engine.h`, `src/lightfeather_engine.cpp` — окно Win32, игровой цикл, таймер, `IGame`, `Engine::Run(IGame&)`
- `LatencyContext` / `Engine::SetLowLatency` — маркеры кадра (input → simulation → render submit → DXGI present), статистика задержки и Reflex-подобное пейсинг-ожидание swap chain перед сэмплингом ввода. `renderSubmitMs` заканчивается перед вызовом `Present`, `presentMs` измеряет сам вызов, а `renderMs` сохраняет комбинированное значение для существующих клиентов. Настоящий NVIDIA Reflex требует закрытого SDK от NVIDIA, но использует тот же DXGI-механизм (waitable swap chain + максимальная очередь кадров 1).

## Константы по умолчанию
- `EngineConfig::kDefaultWidth` / `kDefaultHeight` (960×720), `kDefaultWindowTitle`, `kDefaultWindowClass` — параметры окна по умолчанию; `Engine` инициализирует размер клиентской области из `EngineConfig` (единственный источник значений).
- В `src/lightfeather_engine.cpp` вынесены константы игрового цикла и задержки: HID usage сырой мыши, перевод тиков `QueryPerformanceCounter` в мс, альфа EMA для средних frame/latency, границы `dt`, число кадров в очереди DXGI для обычного и низколатентного режимов.

## Сборка (CMake)
```powershell
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
```

Использование см. в репозитории игры [LightFeatherGame/hunters-and-ducks](https://github.com/LightFeatherGame/hunters-and-ducks).

## 2D и 3D независимость
Рендер (в `deps/lightfeather-renderer`) поддерживает 2D- и 3D-игры независимо:
- 2D-игра использует только `BeginFrame` / `DrawRect` / `DrawTextured*` / `EndFrame`. 3D-ресурсы (шейдеры 3D, depth/stencil view, offscreen/post targets, shadow) создаются лениво при первом вызове `Begin3D`, поэтому неудачная/отсутствующая инициализация 3D не мешает 2D-игре.
- 3D-игра обязан вызвать `Begin3D` / `DrawMesh` / `End3D` (и `BeginShadowPass`/`EndShadowPass` для теней); 2D-доступ после `End3D` восстанавливается автоматически.
- Post-процессинг включается через `SetPostProcess` и создаётся лениво при первом 3D-кадре, если включён.
