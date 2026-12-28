# Дескрипторы и форматы ассетов

Единая справка по `AssetManager` (`include/lightfeather_assets.h`, `src/lightfeather_assets.cpp`): жизненный цикл `AssetId`, поддерживаемые форматы и границы контейнеров.

## Дескриптор `AssetId`

`AssetId` — 32-битный индекс (`uint32_t`), `0` (`AssetManager::InvalidAsset`) означает отсутствие ресурса. Идентификатор выдаётся при первом `Load()`/`LoadMemory()` и сохраняется при `Reload()`; повторная загрузка того же `(AssetType, ключ)` возвращает тот же `AssetId` и увеличивает счётчик ссылок.

| Состояние | Смысл |
| --- | --- |
| `Pending` | Запрос в очереди (`maxConcurrentLoads`). |
| `Loading` | Чтение/декодирование на воркере или ожидание главного потока для commit. |
| `Ready` | Ресурс создан, типизированный getter возвращает валидное значение. |
| `Failed` | Ошибка чтения/декодирования/commit; причина в `LastError(id)` / `Info(id).error`. |

- Успешный `Load`/`LoadMemory` и каждый cache hit владеют одной ссылкой. `AddRef()` добавляет ссылку на завершённую запись, `Release()` снимает её. Запись с нулём ссылок остаётся в кэше до `UnloadUnused()` или LRU-вытеснения; записи со ссылками не вытесняются.
- `Find()` / `FindMemory()` не владеют ссылкой. `Get*()` возвращают валидные значения только в состоянии `Ready`; возвращённые GPU-хендлы и указатели нужно использовать в главном потоке.
- Файлы нормализуются без учёта регистра, `/` и `\` эквивалентны. Ключи `LoadMemory()` регистрируются отдельно от файлов и не поддерживают `Reload()`.
- `Poll()` вызывается движком перед `IGame::Update()` и исполняет готовые `ReadyCallback` в главном потоке. `WaitUntil()` / `LoadBlocking()` удобны для экранов загрузки и тестов.
- `Engine::Assets()` лениво создаёт `AssetManager`; `Audio` создаётся только при первом `Sound`. GPU-ресурсы (`Texture`, `Mesh`, `VolumeTexture`) принадлежат `Renderer` до его `Shutdown()`.

## Типы и форматы

| `AssetType` | Поддерживаемые форматы | Геттер / результат |
| --- | --- | --- |
| `Bytes` | Любые байты файла или памяти | `GetBytes()` → `const std::vector<uint8_t>*` |
| `Texture` | LFRG, BMP, 24/32-битный TGA (включая RLE), PNG/JPG/GIF/TIFF/ICO/JXR через WIC | `GetTexture()` → `Renderer::TextureId` (RGBA8, начало сверху слева) |
| `Mesh` | LFMH, Wavefront OBJ | `GetMesh()` → `Renderer::MeshId` (`Vertex3D`, индексы `uint32_t`) |
| `Sound` | WAV (PCM / IEEE float) | `GetSound()` → `SoundId` через `Audio::LoadWavMemory()` |
| `Data` | Бинарный `DataStore` (`.bin`/`.dat`/сигнатура `CDAT`), текст (`.txt`/прочее), JSON (`.json`) | `GetData()` → `const DataStore*` |
| `VolumeTexture` | LFV3 (3D RGBA8) | `GetVolumeTexture()` → `const VolumeTextureData*`, `GetVolumeTextureHandle()` → `Renderer::VolumeTextureId` (опционально) |
| `Shader` | HLSL-исходник (`.hlsl`/прочее) или скомпилированный байткод (`.cso`/`.dxbc`) | `GetShader()` → `const ShaderData*`, `AssetManager::CompileShader()` → `ShaderCompileResult` |

### Бинарные контейнеры (little-endian)

Все multipoint-поля читаются в порядке little-endian; размеры и границы проверяются до выделения/копирования данных.

**LFRG** (2D RGBA8, 12-байтный заголовок; `EncodeTextureRGBA()`):
| Смещение | Размер | Поле |
| --- | --- | --- |
| 0 | 4 | `"LFRG"` (`0x47524C4C`) |
| 4 | 4 | `width` (`int32`, 1..16384) |
| 8 | 4 | `height` (`int32`, 1..16384) |
| 12 | `width*height*4` | Пиксели RGBA8, построчно сверху вниз |

Допускаются лишние байты в конце файла; недостаточный объём отклоняется.

**LFMH** (индексированный меш, 20-байтный заголовок; `EncodeMesh()`):
| Смещение | Размер | Поле |
| --- | --- | --- |
| 0 | 4 | `"LFMH"` (`0x47484D4C`) |
| 4 | 2 | Версия = 1 |
| 6 | 2 | Зарезервировано = 0 |
| 8 | 4 | `vertexCount` (`int32` > 0) |
| 12 | 4 | `indexCount` (`int32` > 0, кратно 3) |
| 16 | 4 | CRC32C от вершин и индексов |
| 20 | `vertexCount * 48` | `Vertex3D`: 12 `float` (`x,y,z,nx,ny,nz,r,g,b,a,u,v`) |
| … | `indexCount * 4` | Индексы `uint32`, каждый < `vertexCount` |

Размер payload должен в точности совпадать с `vertexCount*48 + indexCount*4`.

**LFV3** (3D RGBA8, 20-байтный заголовок; `EncodeVolumeRGBA()`):
| Смещение | Размер | Поле |
| --- | --- | --- |
| 0 | 4 | `"LFV3"` (`0x3356464C`) |
| 4 | 4 | `width` (`int32`, 1..1024) |
| 8 | 4 | `height` (`int32`, 1..1024) |
| 12 | 4 | `depth` (`int32`, 1..1024) |
| 16 | 4 | Флаги/версия, сейчас 0 |
| 20 | `width*height*depth*4` | Воксели RGBA8, slice-major (`z`, затем `y`, затем `x`) |

Размер payload должен в точности совпадать с `width*height*depth*4`. CPU-данные (`VolumeTextureData`) являются источником истины; GPU-хендл создаётся, только если `Renderer` готов.

**LFBP v1** (бандл ассетов пайплайна контента; `include/lightfeather_asset_bundle.h`, `src/lightfeather_asset_bundle.cpp`):
| Смещение | Размер | Поле |
| --- | --- | --- |
| 0 | 4 | `"LFBP"` |
| 4 | 2 | Версия = 1 |
| 6 | 2 | `entryCount` (`uint16`) |
| 8 | 4 | CRC32C заголовка (байты 0..7 и таблица записей, без самого поля CRC) |
| 12 | `entryCount * (24 + keyLen)` | Таблица записей |

Каждая запись (24 байта + ключ): `type` (`uint8`, значение `AssetType`), `keyLen` (`uint16`), `reserved` (1 байт = 0), `offset` (`uint64`), `payloadSize` (`uint64`), `crc32c` (`uint32`), затем `keyLen` байт ключа. За ключами следуют сырые payload-ы в том же порядке: LFRG/LFMH/LFV3 или исходные файлы (WAV, DataStore, HLSL, байты). Каждый payload проверяется собственным CRC32C; дубликаты `(type, key)` и ключи с разделителями пути отклоняются. Кодирование/декодирование: `EncodeBundle()`, `DecodeBundle()`, `Bundle::Save()` / `Bundle::Load()`.

### Текстовые и системные форматы

- **OBJ**: `v`, `vt`, `vn`, `f` (`v`, `v/vt`, `v//vn`, `v/vt/vn`, отрицательные индексы), полигоны разбиваются веером на треугольники; `o`/`g`/`s`/`mtllib`/`usemtl` и неизвестные теги игнорируются. Если нормали не заданы, они вычисляются по геометрии. Выбор OBJ делается по расширению `.obj` или по характерному началу текста (`#`, `v `, `vt`, `vn`, `f `, `o `, `g `, `s `); иначе данные разбираются как LFMH.
- **TGA**: `colorMapType == 0`, типы 2/10 (24/32-bit truecolor, uncompressed/RLE) и 3/11 (grayscale); сигнатуры нет, поэтому требуется расширение `.tga`, `.icb` или `.vda`.
- **BMP и WIC**: `"BM"` определяется по сигнатуре; PNG/JPG/GIF/TIFF/ICO/JXR — по расширению через Windows Imaging Component (с откатом к встроенному BMP-декодеру).
- **WAV / Data / Shader**: разбираются в главном потоке при commit. `ShaderData` хранит исходник или байткод; `CompileShader(shader, entryPoint, target, optimize)` компилирует HLSL через `Renderer::CompileShaderSource()`, а для `.cso`/`.dxbc` возвращает байткод как есть.

## Удобные методы

- Загрузка: `Load()`, `LoadMemory()`, `LoadBytes()`, `LoadTexture()`, `LoadModel()`/`LoadMesh()`, `LoadSound()`, `LoadData()`, `LoadVolumeTexture()`, `LoadShader()`.
- Состояние: `State()`, `IsReady()`, `IsFailed()`, `IsLoading()`, `Info()`, `LastError()`, `Stats()`.
- Управление: `Poll()`, `WaitUntil()`, `WaitAll()`, `LoadBlocking()`, `AddRef()`, `Release()`, `UnloadUnused()`, `Reload()`, `Shutdown()`.
- Кодирование payload-ов для инструментов и тестов: `EncodeTextureRGBA()`, `EncodeMesh()`, `EncodeVolumeRGBA()`.
- Декодеры, общие с пайплайном контента (те же пути, что и при `Load()`): `DecodeTextureImage()`, `DecodeObj()`, `DecodeMeshData()`, `DecodeVolumeImage()`.

Динамические проверки декодеров и жизненного цикла содержатся в `tests/asset_manager_test.cpp`; бандлы и конвертеры проверяются в `tests/asset_bundle_test.cpp`.
