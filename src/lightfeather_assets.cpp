#include "lightfeather_assets.h"
#include "lightfeather_engine.h"
#include <algorithm>
#include <cstring>
#include <exception>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>
#include <windows.h>

namespace lightfeather {
namespace {

static_assert(sizeof(Vertex3D) == 10 * sizeof(float), "Vertex3D must be tightly packed");

constexpr uint32_t kMeshMagic = 0x47484D4Cu; // "LFMH" little-endian
constexpr uint16_t kMeshVersion = 1;
constexpr uint32_t kRgbaMagic = 0x47524C4Cu; // "LFRG" little-endian
constexpr size_t kRgbaHeaderBytes = 12;
constexpr size_t kMeshHeaderBytes = 20;
constexpr int kMaxTextureDimension = 16384;

bool IsValidType(AssetType type) {
    return static_cast<unsigned int>(type) < static_cast<unsigned int>(AssetType::Count);
}

uint16_t ReadU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

int32_t ReadI32(const uint8_t* p) {
    return static_cast<int32_t>(ReadU32(p));
}

float ReadF32(const uint8_t* p) {
    const uint32_t bits = ReadU32(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void WriteU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void WriteU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void WriteF32(uint8_t* p, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    WriteU32(p, bits);
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring wide(static_cast<size_t>(len - 1), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, &wide[0], len) <= 0) {
        return {};
    }
    return wide;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.c_str(), -1,
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string utf8(static_cast<size_t>(len - 1), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.c_str(), -1, &utf8[0], len,
                            nullptr, nullptr) <= 0) {
        return {};
    }
    return utf8;
}

std::string LowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string Extension(const std::string& key) {
    const size_t slash = key.find_last_of("/\\");
    const size_t dot = key.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
    return LowerAscii(key.substr(dot + 1));
}

bool ReadWholeFile(const std::string& utf8Path, size_t maxBytes, std::vector<uint8_t>& out,
                   std::string& error) {
    const std::wstring wide = Utf8ToWide(utf8Path);
    if (wide.empty()) {
        error = "invalid UTF-8 path";
        return false;
    }
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "cannot open file: " + utf8Path + " (win32 error " +
                std::to_string(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER info = {};
    if (!GetFileSizeEx(file, &info) || info.QuadPart < 0) {
        error = "cannot determine file size: " + utf8Path;
        CloseHandle(file);
        return false;
    }
    const uint64_t rawSize = static_cast<uint64_t>(info.QuadPart);
    if (rawSize > static_cast<uint64_t>((std::numeric_limits<size_t>::max)()) ||
        static_cast<size_t>(rawSize) > maxBytes) {
        error = "file exceeds maxFileBytes (" + std::to_string(rawSize) + " > " +
                std::to_string(maxBytes) + ")";
        CloseHandle(file);
        return false;
    }
    const size_t size = static_cast<size_t>(rawSize);
    out.resize(size);
    size_t offset = 0;
    while (offset < size) {
        const size_t remaining = size - offset;
        const DWORD chunk = static_cast<DWORD>((std::min)(remaining,
            static_cast<size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD read = 0;
        if (!ReadFile(file, out.data() + offset, chunk, &read, nullptr) || read == 0) {
            error = "short read: " + utf8Path;
            out.clear();
            CloseHandle(file);
            return false;
        }
        offset += read;
    }
    CloseHandle(file);
    return true;
}

// --- Image decoders (produce top-left-origin RGBA8) ---

bool HasRgbaMagic(const std::vector<uint8_t>& bytes) {
    return bytes.size() >= sizeof(uint32_t) && ReadU32(bytes.data()) == kRgbaMagic;
}

bool DecodeRawRgba(const std::vector<uint8_t>& bytes, int& width, int& height,
                   std::vector<uint8_t>& rgba, std::string& error) {
    if (bytes.size() < kRgbaHeaderBytes) {
        error = "truncated LFRG header";
        return false;
    }
    width = ReadI32(bytes.data() + 4);
    height = ReadI32(bytes.data() + 8);
    if (width <= 0 || height <= 0 || width > kMaxTextureDimension ||
        height > kMaxTextureDimension) {
        error = "invalid LFRG dimensions";
        return false;
    }
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (bytes.size() - kRgbaHeaderBytes < expected) {
        error = "truncated LFRG pixel data";
        return false;
    }
    rgba.assign(bytes.begin() + kRgbaHeaderBytes, bytes.begin() + kRgbaHeaderBytes + expected);
    return true;
}

bool DecodeTga(const std::vector<uint8_t>& bytes, int& width, int& height,
               std::vector<uint8_t>& rgba, std::string& error) {
    if (bytes.size() < 18) {
        error = "truncated TGA header";
        return false;
    }
    const uint8_t idLength = bytes[0];
    const uint8_t colorMapType = bytes[1];
    const uint8_t imageType = bytes[2];
    const bool rle = imageType == 10 || imageType == 11;
    const bool grayscale = imageType == 3 || imageType == 11;
    const bool truecolor = imageType == 2 || imageType == 10;
    if (colorMapType != 0 || (!grayscale && !truecolor)) {
        error = "unsupported TGA image type";
        return false;
    }
    const int rawWidth = ReadU16(bytes.data() + 12);
    const int rawHeight = ReadU16(bytes.data() + 14);
    const int pixelDepth = bytes[16];
    const uint8_t descriptor = bytes[17];
    const int channels = (pixelDepth + 7) / 8;
    if (rawWidth <= 0 || rawHeight <= 0 || rawWidth > kMaxTextureDimension ||
        rawHeight > kMaxTextureDimension ||
        (grayscale && pixelDepth != 8) ||
        (truecolor && pixelDepth != 24 && pixelDepth != 32)) {
        error = "unsupported TGA pixel format";
        return false;
    }
    width = rawWidth;
    height = rawHeight;
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t offset = 18u + static_cast<size_t>(idLength);
    if (offset > bytes.size()) {
        error = "truncated TGA ID field";
        return false;
    }
    rgba.resize(pixelCount * 4u);
    const bool topOrigin = (descriptor & 0x20u) != 0;
    const bool rightOrigin = (descriptor & 0x10u) != 0;
    size_t pos = offset;
    size_t decoded = 0;

    auto setPixel = [&](size_t index, const uint8_t* src) {
        const size_t srcRow = index / static_cast<size_t>(width);
        const size_t srcColumn = index % static_cast<size_t>(width);
        const size_t dstRow = topOrigin ? srcRow : static_cast<size_t>(height - 1) - srcRow;
        const size_t dstColumn = rightOrigin ? static_cast<size_t>(width - 1) - srcColumn : srcColumn;
        const size_t dst = (dstRow * static_cast<size_t>(width) + dstColumn) * 4u;
        if (grayscale) {
            rgba[dst] = rgba[dst + 1] = rgba[dst + 2] = src[0];
            rgba[dst + 3] = 255;
        } else {
            rgba[dst] = src[2];
            rgba[dst + 1] = src[1];
            rgba[dst + 2] = src[0];
            rgba[dst + 3] = channels == 4 ? src[3] : 255;
        }
    };

    while (decoded < pixelCount) {
        if (!rle) {
            if (bytes.size() - pos < static_cast<size_t>(channels)) {
                error = "truncated TGA pixel data";
                return false;
            }
            setPixel(decoded++, bytes.data() + pos);
            pos += static_cast<size_t>(channels);
            continue;
        }
        if (bytes.size() - pos < 1) {
            error = "truncated TGA RLE packet";
            return false;
        }
        const uint8_t packet = bytes[pos++];
        const size_t repeat = static_cast<size_t>(packet & 0x7Fu) + 1u;
        if (decoded + repeat > pixelCount) {
            error = "TGA RLE packet exceeds pixel count";
            return false;
        }
        if (packet & 0x80u) {
            if (bytes.size() - pos < static_cast<size_t>(channels)) {
                error = "truncated TGA RLE data";
                return false;
            }
            const uint8_t* pixel = bytes.data() + pos;
            for (size_t i = 0; i < repeat; ++i) setPixel(decoded++, pixel);
            pos += static_cast<size_t>(channels);
        } else {
            const size_t runBytes = repeat * static_cast<size_t>(channels);
            if (bytes.size() - pos < runBytes) {
                error = "truncated TGA RLE literal run";
                return false;
            }
            for (size_t i = 0; i < repeat; ++i) {
                setPixel(decoded++, bytes.data() + pos + i * static_cast<size_t>(channels));
            }
            pos += runBytes;
        }
    }
    return true;
}

bool DecodeBmp(const std::vector<uint8_t>& bytes, int& width, int& height,
               std::vector<uint8_t>& rgba, std::string& error) {
    if (bytes.size() < 54 || bytes[0] != 'B' || bytes[1] != 'M') {
        error = "invalid BMP header";
        return false;
    }
    const uint32_t pixelOffset = ReadU32(bytes.data() + 10);
    const uint32_t dibSize = ReadU32(bytes.data() + 14);
    const int64_t rawWidth = ReadI32(bytes.data() + 18);
    const int64_t rawHeight = ReadI32(bytes.data() + 22);
    const uint16_t planes = ReadU16(bytes.data() + 26);
    const uint16_t bpp = ReadU16(bytes.data() + 28);
    const uint32_t compression = ReadU32(bytes.data() + 30);
    const bool topDown = rawHeight < 0;
    const int64_t absHeight = topDown ? -rawHeight : rawHeight;
    if (dibSize < 40 || planes != 1 || compression != 0 || rawWidth <= 0 || absHeight <= 0 ||
        rawWidth > kMaxTextureDimension || absHeight > kMaxTextureDimension ||
        (bpp != 24 && bpp != 32)) {
        error = "unsupported BMP format";
        return false;
    }
    const uint64_t minimumOffset = 14ull + static_cast<uint64_t>(dibSize);
    if (static_cast<uint64_t>(pixelOffset) < minimumOffset || pixelOffset > bytes.size()) {
        error = "invalid BMP pixel offset";
        return false;
    }
    width = static_cast<int>(rawWidth);
    height = static_cast<int>(absHeight);
    const size_t channels = bpp / 8u;
    const size_t stride = ((static_cast<size_t>(width) * channels + 3u) / 4u) * 4u;
    const size_t available = bytes.size() - static_cast<size_t>(pixelOffset);
    if (stride > available / static_cast<size_t>(height)) {
        error = "truncated BMP pixel data";
        return false;
    }
    rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    for (int row = 0; row < height; ++row) {
        const size_t srcRow = topDown ? static_cast<size_t>(row)
                                      : static_cast<size_t>(height - 1 - row);
        const uint8_t* src = bytes.data() + pixelOffset + srcRow * stride;
        uint8_t* dst = rgba.data() + static_cast<size_t>(row) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            const uint8_t* p = src + static_cast<size_t>(x) * channels;
            dst[x * 4 + 0] = p[2];
            dst[x * 4 + 1] = p[1];
            dst[x * 4 + 2] = p[0];
            // BI_RGB 32-bit BMPs reserve the high byte, so their alpha is opaque.
            dst[x * 4 + 3] = 255;
        }
    }
    return true;
}

bool DecodeTexture(const std::vector<uint8_t>& bytes, const std::string& key,
                   int& width, int& height, std::vector<uint8_t>& rgba, std::string& error) {
    if (HasRgbaMagic(bytes)) return DecodeRawRgba(bytes, width, height, rgba, error);
    if (bytes.size() >= 2 && bytes[0] == 'B' && bytes[1] == 'M') {
        return DecodeBmp(bytes, width, height, rgba, error);
    }
    const std::string ext = Extension(key);
    if (ext == "bmp") return DecodeBmp(bytes, width, height, rgba, error);
    if (ext == "tga" || ext == "icb" || ext == "vda") {
        return DecodeTga(bytes, width, height, rgba, error);
    }
    error = "unsupported texture format (expected LFRG, TGA or BMP)";
    return false;
}

// --- Mesh codec ---

bool DecodeMesh(const std::vector<uint8_t>& bytes, std::vector<Vertex3D>& vertices,
                std::vector<uint32_t>& indices, std::string& error) {
    if (bytes.size() < kMeshHeaderBytes) {
        error = "truncated LFMH header";
        return false;
    }
    if (ReadU32(bytes.data()) != kMeshMagic) {
        error = "invalid mesh magic";
        return false;
    }
    if (ReadU16(bytes.data() + 4) != kMeshVersion) {
        error = "unsupported mesh version";
        return false;
    }
    const int32_t vertexCount = ReadI32(bytes.data() + 8);
    const int32_t indexCount = ReadI32(bytes.data() + 12);
    const uint32_t checksum = ReadU32(bytes.data() + 16);
    if (vertexCount <= 0 || indexCount <= 0 || (indexCount % 3) != 0) {
        error = "invalid mesh counts";
        return false;
    }
    const size_t vertexBytes = static_cast<size_t>(vertexCount) * sizeof(Vertex3D);
    const size_t indexBytes = static_cast<size_t>(indexCount) * sizeof(uint32_t);
    if (bytes.size() - kMeshHeaderBytes != vertexBytes + indexBytes) {
        error = "mesh payload size mismatch";
        return false;
    }
    const uint8_t* payload = bytes.data() + kMeshHeaderBytes;
    if (DataStore::Crc32c(payload, vertexBytes + indexBytes) != checksum) {
        error = "mesh CRC32C mismatch";
        return false;
    }
    vertices.resize(static_cast<size_t>(vertexCount));
    indices.resize(static_cast<size_t>(indexCount));
    for (int i = 0; i < vertexCount; ++i) {
        const uint8_t* p = payload + static_cast<size_t>(i) * sizeof(Vertex3D);
        Vertex3D& v = vertices[static_cast<size_t>(i)];
        v.x = ReadF32(p + 0);  v.y = ReadF32(p + 4);  v.z = ReadF32(p + 8);
        v.nx = ReadF32(p + 12); v.ny = ReadF32(p + 16); v.nz = ReadF32(p + 20);
        v.r = ReadF32(p + 24); v.g = ReadF32(p + 28); v.b = ReadF32(p + 32); v.a = ReadF32(p + 36);
    }
    const uint8_t* idx = payload + vertexBytes;
    for (int i = 0; i < indexCount; ++i) {
        const uint32_t value = ReadU32(idx + static_cast<size_t>(i) * 4u);
        if (value >= static_cast<uint32_t>(vertexCount)) {
            error = "mesh index out of range";
            return false;
        }
        indices[static_cast<size_t>(i)] = value;
    }
    return true;
}

} // namespace

// ------------------------------------------------------------
// AssetManager entry and commit payloads
// ------------------------------------------------------------
struct AssetManager::DecodedPayload {
    bool decodeOk = false;
    std::string decodeError;
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> rgba;
    int width = 0;
    int height = 0;
    std::vector<Vertex3D> vertices;
    std::vector<uint32_t> indices;
};

struct AssetManager::PreparedResource {
    std::unique_ptr<std::vector<uint8_t>> bytes;
    std::unique_ptr<DataStore> data;
    Renderer::TextureId texture = Renderer::InvalidTexture;
    Renderer::MeshId mesh = Renderer::InvalidMesh;
    SoundId sound = Audio::InvalidSound;
    size_t cachedBytes = 0;
};

struct AssetManager::Entry {
    AssetId id = 0;
    AssetType type = AssetType::Bytes;
    AssetState state = AssetState::Pending;
    std::string key;    // normalized lookup key
    std::string source; // original path or memory key
    std::string error;
    bool fromMemory = false;
    uint32_t references = 0;
    uint64_t touchOrder = 0;

    std::vector<uint8_t> inputBytes; // retained until the worker claims it
    std::vector<ReadyCallback> callbacks;
    JobHandle job;

    // Worker output, published under m_mutex and moved out by Poll().
    bool hasPayload = false;
    bool committing = false;
    DecodedPayload payload;

    // Committed resources (main-thread commit, reads under m_mutex).
    std::unique_ptr<std::vector<uint8_t>> bytes;
    std::unique_ptr<DataStore> data;
    Renderer::TextureId texture = Renderer::InvalidTexture;
    Renderer::MeshId mesh = Renderer::InvalidMesh;
    SoundId sound = Audio::InvalidSound;
    size_t cachedBytes = 0;
};

// ------------------------------------------------------------
// Construction / shutdown
// ------------------------------------------------------------
AssetManager::AssetManager(Engine& engine, const AssetConfig& config) {
    Init(engine.Jobs(), &engine.GetRenderer(), nullptr, &engine, config);
}

AssetManager::AssetManager(JobSystem& jobs, Renderer* renderer, Audio* audio,
                           const AssetConfig& config) {
    Init(jobs, renderer, audio, nullptr, config);
}

void AssetManager::Init(JobSystem& jobs, Renderer* renderer, Audio* audio, Engine* engine,
                        const AssetConfig& config) {
    m_jobs = &jobs;
    m_renderer = renderer;
    m_audio = audio;
    m_engine = engine;
    m_config = config;
}

AssetManager::~AssetManager() {
    Shutdown();
}

Audio* AssetManager::ResolveAudio(bool createIfMissing) {
    if (m_engine) {
        if (!createIfMissing && !m_engine->HasAudio()) return nullptr;
        return &m_engine->GetAudio();
    }
    return m_audio;
}

void AssetManager::Shutdown() {
    std::vector<JobHandle> handles;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutdown) return;
        m_shutdown = true;
        m_queue.clear();
        handles.reserve(m_entries.size());
        for (const auto& entry : m_entries) {
            if (entry && entry->job.IsValid()) handles.push_back(entry->job);
        }
    }

    for (const JobHandle& handle : handles) {
        try {
            handle.Wait();
        } catch (...) {
            // The job's error is irrelevant during shutdown. The worker either
            // published a payload or skipped it after observing m_shutdown.
        }
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& entry : m_entries) {
        if (!entry) continue;
        entry->callbacks.clear();
        ReleaseResources(*entry);
    }
    m_entries.clear();
    m_byKey.clear();
    m_cacheBytes = 0;
    m_inFlight = 0;
}

void AssetManager::ReleaseResources(Entry& entry) {
    if (entry.sound != Audio::InvalidSound) {
        Audio* audio = ResolveAudio(false);
        if (audio) audio->DestroySound(entry.sound);
        entry.sound = Audio::InvalidSound;
    }
    // Renderer textures/meshes remain owned by Renderer until its Shutdown().
    entry.texture = Renderer::InvalidTexture;
    entry.mesh = Renderer::InvalidMesh;
    entry.bytes.reset();
    entry.data.reset();
    if (entry.cachedBytes <= m_cacheBytes) m_cacheBytes -= entry.cachedBytes;
    else m_cacheBytes = 0;
    entry.cachedBytes = 0;
}

// ------------------------------------------------------------
// Requests
// ------------------------------------------------------------
std::string AssetManager::NormalizeKey(AssetType type, const std::string& key, bool fromMemory) {
    std::string result;
    result.reserve(key.size() + 6);
    result.push_back(static_cast<char>('0' + static_cast<int>(type)));
    result.push_back(':');
    if (fromMemory) result.append("mem:");
    for (char c : key) {
        if (c == '\\') c = '/';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        result.push_back(c);
    }
    return result;
}

std::shared_ptr<AssetManager::Entry> AssetManager::FindEntry(AssetId id) const {
    if (id == InvalidAsset) return nullptr;
    std::lock_guard<std::mutex> lock(m_mutex);
    const size_t index = static_cast<size_t>(id - 1);
    if (index >= m_entries.size()) return nullptr;
    return m_entries[index];
}

AssetId AssetManager::Find(AssetType type, const std::string& key) const {
    if (!IsValidType(type) || key.empty()) return InvalidAsset;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_byKey.find(NormalizeKey(type, key, false));
    return it == m_byKey.end() ? InvalidAsset : it->second;
}

AssetId AssetManager::FindMemory(AssetType type, const std::string& key) const {
    if (!IsValidType(type) || key.empty()) return InvalidAsset;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_byKey.find(NormalizeKey(type, key, true));
    return it == m_byKey.end() ? InvalidAsset : it->second;
}

AssetId AssetManager::Load(AssetType type, const std::string& path, ReadyCallback onReady) {
    return Acquire(type, path, false, {}, false, std::move(onReady));
}

AssetId AssetManager::Load(AssetType type, const std::wstring& path, ReadyCallback onReady) {
    return Load(type, WideToUtf8(path), std::move(onReady));
}

AssetId AssetManager::LoadMemory(AssetType type, const std::string& key,
                                 std::vector<uint8_t> bytes, ReadyCallback onReady) {
    return Acquire(type, key, true, std::move(bytes), true, std::move(onReady));
}

AssetId AssetManager::Acquire(AssetType type, const std::string& key, bool fromMemory,
                              std::vector<uint8_t> bytes, bool hasBytes,
                              ReadyCallback onReady) {
    if (!IsValidType(type) || key.empty()) return InvalidAsset;
    const std::string normalized = NormalizeKey(type, key, fromMemory);
    std::vector<std::pair<AssetId, ReadyCallback>> immediateCallbacks;
    AssetId id = InvalidAsset;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutdown) return InvalidAsset;
        ++m_requests;

        const auto it = m_byKey.find(normalized);
        if (it != m_byKey.end()) {
            ++m_cacheHits;
            id = it->second;
            auto& entry = m_entries[static_cast<size_t>(id - 1)];
            ++entry->references;
            entry->touchOrder = ++m_touchCounter;
            if (onReady) {
                if (entry->state == AssetState::Pending || entry->state == AssetState::Loading) {
                    entry->callbacks.push_back(std::move(onReady));
                } else {
                    immediateCallbacks.emplace_back(id, std::move(onReady));
                }
            }
        } else {
            if (m_nextId == (std::numeric_limits<AssetId>::max)()) return InvalidAsset;
            auto entry = std::make_shared<Entry>();
            id = m_nextId++;
            entry->id = id;
            entry->type = type;
            entry->state = AssetState::Pending;
            entry->key = normalized;
            entry->source = key;
            entry->fromMemory = fromMemory;
            entry->references = 1;
            entry->touchOrder = ++m_touchCounter;
            if (hasBytes) entry->inputBytes = std::move(bytes);
            if (onReady) entry->callbacks.push_back(std::move(onReady));

            m_byKey.emplace(normalized, id);
            m_entries.push_back(std::move(entry));
            m_queue.push_back(m_entries[static_cast<size_t>(id - 1)]);
            Dispatch();
        }
    }

    std::exception_ptr firstError;
    for (auto& completion : immediateCallbacks) {
        try {
            if (completion.second) completion.second(completion.first, IsReady(completion.first));
        } catch (...) {
            if (!firstError) firstError = std::current_exception();
        }
    }
    if (firstError) std::rethrow_exception(firstError);
    return id;
}

void AssetManager::Dispatch() {
    // Caller holds m_mutex.
    while (!m_shutdown && !m_queue.empty() &&
           (m_config.maxConcurrentLoads == 0 || m_inFlight < m_config.maxConcurrentLoads)) {
        auto entry = std::move(m_queue.back());
        m_queue.pop_back();
        SubmitLoad(entry);
    }
}

void AssetManager::SubmitLoad(const std::shared_ptr<Entry>& entry) {
    // Caller holds m_mutex.
    ++m_inFlight;
    entry->state = AssetState::Loading;
    std::vector<uint8_t> input = std::move(entry->inputBytes);
    const std::string source = entry->source;
    const std::string normalizedKey = entry->key;
    const AssetType type = entry->type;
    const bool fromMemory = entry->fromMemory;
    const size_t maxFileBytes = m_config.maxFileBytes;
    JobSystem* jobs = m_jobs;

    entry->job = jobs->Submit([this, entry, input = std::move(input), source, normalizedKey,
                               type, fromMemory, maxFileBytes]() mutable {
        DecodedPayload result;
        try {
            bool ok = false;
            std::string error;
            if (!fromMemory) {
                std::vector<uint8_t> fileBytes;
                ok = ReadWholeFile(source, maxFileBytes, fileBytes, error);
                if (ok) {
                    ok = DecodePayload(type, normalizedKey, fileBytes, result, error);
                    if (ok) result.bytes = std::move(fileBytes);
                }
            } else {
                ok = DecodePayload(type, normalizedKey, input, result, error);
                if (ok) result.bytes = std::move(input);
            }
            result.decodeOk = ok;
            result.decodeError = ok ? std::string{} : std::move(error);
        } catch (const std::bad_alloc&) {
            result = DecodedPayload{};
            result.decodeError = "out of memory while decoding asset";
        } catch (const std::exception& e) {
            result = DecodedPayload{};
            result.decodeError = std::string("asset decode exception: ") + e.what();
        } catch (...) {
            result = DecodedPayload{};
            result.decodeError = "unknown asset decode exception";
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_inFlight > 0) --m_inFlight;
        if (m_shutdown) return;
        entry->payload = std::move(result);
        entry->hasPayload = true;
    });

    if (!entry->job.IsValid()) {
        if (m_inFlight > 0) --m_inFlight;
        entry->payload = DecodedPayload{};
        entry->payload.decodeError = "job system rejected load";
        entry->hasPayload = true;
    }
}

bool AssetManager::DecodePayload(AssetType type, const std::string& key,
                                 std::vector<uint8_t>& bytes, DecodedPayload& out,
                                 std::string& error) {
    switch (type) {
    case AssetType::Bytes:
    case AssetType::Sound:
    case AssetType::Data:
        return true; // parsed/committed on the main thread
    case AssetType::Texture:
        return DecodeTexture(bytes, key, out.width, out.height, out.rgba, error);
    case AssetType::Mesh:
        return DecodeMesh(bytes, out.vertices, out.indices, error);
    default:
        error = "unsupported asset type";
        return false;
    }
}

// ------------------------------------------------------------
// Main-thread commit pump
// ------------------------------------------------------------
bool AssetManager::Commit(AssetType type, const std::string& source, DecodedPayload& decoded,
                          PreparedResource& out, std::string& error) {
    switch (type) {
    case AssetType::Bytes:
        out.bytes = std::make_unique<std::vector<uint8_t>>(std::move(decoded.bytes));
        out.cachedBytes = out.bytes->size();
        return true;
    case AssetType::Texture:
        if (!m_renderer || !m_renderer->IsReady()) {
            error = "renderer is not initialized";
            return false;
        }
        out.texture = m_renderer->CreateTexture(decoded.rgba.data(), decoded.width, decoded.height);
        if (out.texture == Renderer::InvalidTexture) {
            error = "CreateTexture failed";
            return false;
        }
        return true;
    case AssetType::Mesh:
        if (!m_renderer || !m_renderer->IsReady()) {
            error = "renderer is not initialized";
            return false;
        }
        out.mesh = m_renderer->CreateMesh(
            decoded.vertices.data(), static_cast<int>(decoded.vertices.size()),
            decoded.indices.data(), static_cast<int>(decoded.indices.size()));
        if (out.mesh == Renderer::InvalidMesh) {
            error = "CreateMesh failed";
            return false;
        }
        return true;
    case AssetType::Sound: {
        Audio* audio = ResolveAudio(true);
        if (!audio || !audio->IsReady()) {
            error = "audio subsystem is not ready";
            return false;
        }
        out.sound = audio->LoadWavMemory(decoded.bytes.empty() ? nullptr : decoded.bytes.data(),
                                         decoded.bytes.size());
        if (out.sound == Audio::InvalidSound) {
            error = "WAV decode failed";
            return false;
        }
        return true;
    }
    case AssetType::Data: {
        auto store = std::make_unique<DataStore>();
        const std::string ext = Extension(source);
        bool parsed = false;
        if (ext == "bin" || ext == "dat" ||
            (decoded.bytes.size() >= 4 && std::memcmp(decoded.bytes.data(), "CDAT", 4) == 0)) {
            parsed = store->DeserializeBinary(decoded.bytes.data(), decoded.bytes.size());
        } else {
            const std::string text = decoded.bytes.empty()
                ? std::string()
                : std::string(reinterpret_cast<const char*>(decoded.bytes.data()), decoded.bytes.size());
            parsed = ext == "json" ? store->FromJson(text) : store->DeserializeText(text);
        }
        if (!parsed) {
            error = "failed to parse DataStore";
            return false;
        }
        out.cachedBytes = store->ArenaBytes();
        out.data = std::move(store);
        return true;
    }
    default:
        error = "unsupported asset type";
        return false;
    }
}

size_t AssetManager::Poll() {
    struct WorkItem {
        std::shared_ptr<Entry> entry;
        AssetType type = AssetType::Bytes;
        std::string source;
        DecodedPayload payload;
    };
    std::vector<WorkItem> work;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutdown) return 0;
        for (auto& entry : m_entries) {
            if (!entry || !entry->hasPayload || entry->committing) continue;
            entry->hasPayload = false;
            entry->committing = true;
            WorkItem item;
            item.entry = entry;
            item.type = entry->type;
            item.source = entry->source;
            item.payload = std::move(entry->payload);
            entry->payload = DecodedPayload{};
            work.push_back(std::move(item));
        }
    }

    for (auto& item : work) {
        bool ok = item.payload.decodeOk;
        std::string error = item.payload.decodeError;
        PreparedResource prepared;
        if (ok) ok = Commit(item.type, item.source, item.payload, prepared, error);

        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_shutdown) continue;
        Entry& entry = *item.entry;
        entry.state = ok ? AssetState::Ready : AssetState::Failed;
        entry.error = ok ? std::string{} : std::move(error);
        entry.committing = false;
        entry.texture = prepared.texture;
        entry.mesh = prepared.mesh;
        entry.sound = prepared.sound;
        entry.bytes = std::move(prepared.bytes);
        entry.data = std::move(prepared.data);
        entry.cachedBytes = ok ? prepared.cachedBytes : 0;
        entry.touchOrder = ++m_touchCounter;
        entry.job.Reset();
        entry.inputBytes.clear();
        entry.payload = DecodedPayload{};

        if (ok) {
            m_cacheBytes += entry.cachedBytes;
            ++m_completed;
        } else {
            ++m_failures;
        }
    }

    struct CallbackItem {
        ReadyCallback callback;
        AssetId id = InvalidAsset;
        bool ok = false;
    };
    std::vector<CallbackItem> callbacks;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Dispatch();
        for (auto& entry : m_entries) {
            if (!entry || entry->callbacks.empty() || (entry->state != AssetState::Ready &&
                                                        entry->state != AssetState::Failed)) {
                continue;
            }
            const bool ok = entry->state == AssetState::Ready;
            for (auto& callback : entry->callbacks) {
                callbacks.push_back(CallbackItem{ std::move(callback), entry->id, ok });
            }
            entry->callbacks.clear();
        }
    }

    std::exception_ptr firstError;
    for (auto& item : callbacks) {
        try {
            if (item.callback) item.callback(item.id, item.ok);
        } catch (...) {
            if (!firstError) firstError = std::current_exception();
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_shutdown) EvictIfNeeded();
    }
    if (firstError) std::rethrow_exception(firstError);
    return work.size();
}

bool AssetManager::IsLoading(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    return entry->state == AssetState::Pending || entry->state == AssetState::Loading;
}

bool AssetManager::WaitUntil(AssetId id) {
    while (true) {
        JobHandle handle;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            const size_t index = static_cast<size_t>(id - 1);
            if (id == InvalidAsset || index >= m_entries.size() || !m_entries[index]) return false;
            const auto& entry = m_entries[index];
            if (entry->state == AssetState::Ready || entry->state == AssetState::Failed) {
                return entry->state == AssetState::Ready;
            }
            handle = entry->job;
        }
        if (handle.IsValid()) {
            try {
                handle.Wait();
            } catch (...) {
                // A cancelled/stopped job system never published a payload.
                std::lock_guard<std::mutex> lock(m_mutex);
                const size_t index = static_cast<size_t>(id - 1);
                if (id != InvalidAsset && index < m_entries.size() && m_entries[index] &&
                    !m_entries[index]->hasPayload && m_entries[index]->job.IsDone()) {
                    auto& entry = *m_entries[index];
                    entry.hasPayload = true;
                    entry.payload = DecodedPayload{};
                    entry.payload.decodeError = "asset load job did not complete";
                }
            }
        } else {
            std::this_thread::yield();
        }
        Poll();
    }
}

void AssetManager::WaitAll() {
    while (true) {
        JobHandle handle;
        AssetId pending = InvalidAsset;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const auto& e : m_entries) {
                if (!e) continue;
                if (e->state == AssetState::Pending || e->state == AssetState::Loading) {
                    pending = e->id;
                    handle = e->job;
                    break;
                }
            }
        }
        if (pending == InvalidAsset) {
            Poll();
            return;
        }
        if (handle.IsValid()) {
            try { handle.Wait(); } catch (...) {}
        } else {
            std::this_thread::yield();
        }
        Poll();
    }
}

AssetId AssetManager::LoadBlocking(AssetType type, const std::string& path, bool* ok) {
    const AssetId id = Load(type, path);
    const bool ready = WaitUntil(id);
    if (ok) *ok = ready;
    return id;
}

// ------------------------------------------------------------
// Queries, references, eviction
// ------------------------------------------------------------
AssetState AssetManager::State(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return AssetState::Failed;
    std::lock_guard<std::mutex> lock(m_mutex);
    return entry->state;
}

AssetInfo AssetManager::Info(AssetId id) const {
    auto entry = FindEntry(id);
    AssetInfo info;
    if (!entry) return info;
    std::lock_guard<std::mutex> lock(m_mutex);
    info.id = entry->id;
    info.type = entry->type;
    info.state = entry->state;
    info.key = entry->source;
    info.error = entry->error;
    info.cachedBytes = entry->cachedBytes;
    info.references = entry->references;
    info.fromMemory = entry->fromMemory;
    return info;
}

std::string AssetManager::LastError(AssetId id) const {
    return Info(id).error;
}

const std::vector<uint8_t>* AssetManager::GetBytes(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return nullptr;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (entry->state != AssetState::Ready || !entry->bytes) return nullptr;
    return entry->bytes.get();
}

Renderer::TextureId AssetManager::GetTexture(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return Renderer::InvalidTexture;
    std::lock_guard<std::mutex> lock(m_mutex);
    return entry->state == AssetState::Ready ? entry->texture : Renderer::InvalidTexture;
}

Renderer::MeshId AssetManager::GetMesh(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return Renderer::InvalidMesh;
    std::lock_guard<std::mutex> lock(m_mutex);
    return entry->state == AssetState::Ready ? entry->mesh : Renderer::InvalidMesh;
}

SoundId AssetManager::GetSound(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return Audio::InvalidSound;
    std::lock_guard<std::mutex> lock(m_mutex);
    return entry->state == AssetState::Ready ? entry->sound : Audio::InvalidSound;
}

const DataStore* AssetManager::GetData(AssetId id) const {
    auto entry = FindEntry(id);
    if (!entry) return nullptr;
    std::lock_guard<std::mutex> lock(m_mutex);
    return entry->state == AssetState::Ready ? entry->data.get() : nullptr;
}

bool AssetManager::AddRef(AssetId id) {
    auto entry = FindEntry(id);
    if (!entry) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (entry->state == AssetState::Pending || entry->state == AssetState::Loading) return false;
    ++entry->references;
    entry->touchOrder = ++m_touchCounter;
    return true;
}

size_t AssetManager::RemoveEntry(size_t index) {
    // Caller holds m_mutex. Only terminal entries with no running job are removed.
    auto& entry = m_entries[index];
    if (!entry) return 0;
    m_byKey.erase(entry->key);
    ReleaseResources(*entry);
    entry.reset();
    ++m_evictions;
    return 1;
}

bool AssetManager::Release(AssetId id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const size_t index = static_cast<size_t>(id - 1);
    if (id == InvalidAsset || index >= m_entries.size() || !m_entries[index]) return false;
    auto& entry = m_entries[index];
    if (entry->references > 0) --entry->references;
    EvictIfNeeded();
    return !m_entries[index];
}

size_t AssetManager::UnloadUnused() {
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t removed = 0;
    for (size_t i = 0; i < m_entries.size(); ++i) {
        const auto& entry = m_entries[i];
        if (!entry || entry->references > 0 ||
            (entry->state != AssetState::Ready && entry->state != AssetState::Failed)) {
            continue;
        }
        removed += RemoveEntry(i);
    }
    return removed;
}

void AssetManager::EvictIfNeeded() {
    // Caller holds m_mutex. Only completed, unreferenced CPU-cache entries are
    // eligible; a working set that is still in use may temporarily exceed budget.
    if (m_config.maxCacheBytes == 0 || m_cacheBytes <= m_config.maxCacheBytes) return;
    while (m_cacheBytes > m_config.maxCacheBytes) {
        size_t victim = m_entries.size();
        uint64_t oldest = 0;
        for (size_t i = 0; i < m_entries.size(); ++i) {
            const auto& entry = m_entries[i];
            if (!entry || entry->references > 0 || entry->cachedBytes == 0 ||
                (entry->state != AssetState::Ready && entry->state != AssetState::Failed)) {
                continue;
            }
            if (victim == m_entries.size() || entry->touchOrder < oldest) {
                victim = i;
                oldest = entry->touchOrder;
            }
        }
        if (victim == m_entries.size()) break;
        RemoveEntry(victim);
    }
}

bool AssetManager::Reload(AssetId id, ReadyCallback onReady) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const size_t index = static_cast<size_t>(id - 1);
    if (id == InvalidAsset || index >= m_entries.size() || !m_entries[index] || m_shutdown) {
        return false;
    }
    auto& entry = m_entries[index];
    if (entry->fromMemory || entry->state == AssetState::Pending ||
        entry->state == AssetState::Loading) {
        return false;
    }
    ReleaseResources(*entry);
    entry->state = AssetState::Pending;
    entry->error.clear();
    entry->hasPayload = false;
    entry->committing = false;
    entry->payload = DecodedPayload{};
    entry->job.Reset();
    entry->touchOrder = ++m_touchCounter;
    if (onReady) entry->callbacks.push_back(std::move(onReady));
    m_queue.push_back(entry);
    Dispatch();
    return true;
}

AssetStats AssetManager::Stats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    AssetStats stats;
    stats.inFlight = m_inFlight;
    stats.cacheBytes = m_cacheBytes;
    stats.requests = m_requests;
    stats.cacheHits = m_cacheHits;
    stats.completed = m_completed;
    stats.failures = m_failures;
    stats.evictions = m_evictions;
    for (const auto& entry : m_entries) {
        if (!entry) continue;
        ++stats.total;
        switch (entry->state) {
        case AssetState::Ready: ++stats.ready; break;
        case AssetState::Failed: ++stats.failed; break;
        default:
            ++stats.loading;
            if (entry->hasPayload) ++stats.pendingCommits;
            break;
        }
    }
    return stats;
}

// ------------------------------------------------------------
// Encoders (for tools and tests)
// ------------------------------------------------------------
std::vector<uint8_t> AssetManager::EncodeTextureRGBA(int width, int height, const void* rgba) {
    if (!rgba || width <= 0 || height <= 0 || width > kMaxTextureDimension ||
        height > kMaxTextureDimension) {
        return {};
    }
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    std::vector<uint8_t> out(kRgbaHeaderBytes + pixels);
    WriteU32(out.data(), kRgbaMagic);
    WriteU32(out.data() + 4, static_cast<uint32_t>(width));
    WriteU32(out.data() + 8, static_cast<uint32_t>(height));
    std::memcpy(out.data() + kRgbaHeaderBytes, rgba, pixels);
    return out;
}

std::vector<uint8_t> AssetManager::EncodeMesh(const Vertex3D* vertices, int vertexCount,
                                              const uint32_t* indices, int indexCount) {
    if (!vertices || !indices || vertexCount <= 0 || indexCount <= 0 || (indexCount % 3) != 0) {
        return {};
    }
    const size_t vertexBytes = static_cast<size_t>(vertexCount) * sizeof(Vertex3D);
    const size_t indexBytes = static_cast<size_t>(indexCount) * sizeof(uint32_t);
    std::vector<uint8_t> out(kMeshHeaderBytes + vertexBytes + indexBytes);
    WriteU32(out.data(), kMeshMagic);
    WriteU16(out.data() + 4, kMeshVersion);
    WriteU16(out.data() + 6, 0);
    WriteU32(out.data() + 8, static_cast<uint32_t>(vertexCount));
    WriteU32(out.data() + 12, static_cast<uint32_t>(indexCount));
    uint8_t* payload = out.data() + kMeshHeaderBytes;
    for (int i = 0; i < vertexCount; ++i) {
        const Vertex3D& v = vertices[i];
        uint8_t* p = payload + static_cast<size_t>(i) * sizeof(Vertex3D);
        WriteF32(p + 0, v.x);  WriteF32(p + 4, v.y);  WriteF32(p + 8, v.z);
        WriteF32(p + 12, v.nx); WriteF32(p + 16, v.ny); WriteF32(p + 20, v.nz);
        WriteF32(p + 24, v.r); WriteF32(p + 28, v.g); WriteF32(p + 32, v.b); WriteF32(p + 36, v.a);
    }
    uint8_t* idx = payload + vertexBytes;
    for (int i = 0; i < indexCount; ++i) WriteU32(idx + static_cast<size_t>(i) * 4u, indices[i]);
    WriteU32(out.data() + 16, DataStore::Crc32c(payload, vertexBytes + indexBytes));
    return out;
}

} // namespace lightfeather
