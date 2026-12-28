#pragma once
#include "lightfeather_audio.h"
#include "lightfeather_data.h"
#include "lightfeather_jobs.h"
#include "lightfeather_renderer.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// ------------------------------------------------------------
// LightFeather Engine - asynchronous asset manager
// Worker threads read and decode files via JobSystem; GPU textures/meshes
// and audio sounds are created on the main thread during Poll().
// ------------------------------------------------------------
namespace lightfeather {

class Engine;

inline constexpr const char* kAssetsVersion = "1.2.0";

enum class AssetType : uint8_t {
    Bytes = 0,         // raw file bytes
    Texture = 1,       // RGBA8 image (LFRG, TGA, BMP, PNG, JPG, GIF, TIFF via WIC) -> Renderer::TextureId
    Mesh = 2,          // indexed 3D model/mesh (LFMH, OBJ) -> Renderer::MeshId
    Sound = 3,         // WAV PCM / IEEE float -> SoundId
    Data = 4,          // DataStore config (binary, text or JSON)
    VolumeTexture = 5, // 3D RGBA8 volume texture (LFV3) -> CPU-side VolumeTextureData
    Shader = 6,        // Shader source/bytecode (.hlsl source or .cso/.dxbc compiled blob)
    Count
};

struct VolumeTextureData {
    int width = 0;
    int height = 0;
    int depth = 0;
    std::vector<uint8_t> rgba; // width * height * depth * 4 bytes, slice-major (z, then y, then x)
};

struct ShaderData {
    std::vector<uint8_t> bytecode; // compiled DXBC/CSO bytecode when available
    std::string source;            // original HLSL source when loaded from text
    std::string sourceName;        // original path/key
    bool isBytecode = false;       // true for .cso/.dxbc blobs
};

enum class AssetState : uint8_t {
    Pending = 0,  // queued behind maxConcurrentLoads
    Loading = 1,  // decoding on a worker or waiting for the main-thread commit
    Ready = 2,    // committed and usable
    Failed = 3
};

using AssetId = uint32_t;

struct AssetConfig {
    // Maximum bytes held in decoded CPU-side caches (Bytes and Data entries).
    // Zero references make a completed entry eligible for LRU eviction.
    // 0 disables the limit. Referenced entries are never evicted.
    size_t maxCacheBytes = 64u * 1024u * 1024u;
    // Maximum size of a single file read; protects against corrupt/huge inputs.
    size_t maxFileBytes = 32u * 1024u * 1024u;
    // Maximum simultaneous worker loads. 0 means unlimited.
    uint32_t maxConcurrentLoads = 8;
};

struct AssetInfo {
    AssetId id = 0;
    AssetType type = AssetType::Bytes;
    AssetState state = AssetState::Pending;
    std::string key;        // original UTF-8 path or memory key
    std::string error;      // populated when state == Failed
    size_t cachedBytes = 0; // CPU-side bytes held by this entry
    uint32_t references = 0;
    bool fromMemory = false;
};

struct AssetStats {
    size_t total = 0;          // live entries, including loading and failed
    size_t ready = 0;
    size_t loading = 0;        // Pending + Loading
    size_t failed = 0;
    size_t inFlight = 0;       // submitted worker jobs not yet finished
    size_t pendingCommits = 0; // decoded payloads waiting for Poll()
    size_t cacheBytes = 0;     // CPU-side bytes held by cached entries
    uint64_t requests = 0;
    uint64_t cacheHits = 0;
    uint64_t completed = 0;
    uint64_t failures = 0;
    uint64_t evictions = 0;
};

// Thread-safety: Load/LoadMemory/Find/FindMemory/Release/AddRef/Reload/Poll/
// UnloadUnused/Shutdown are main-thread oriented. Stats/State/Info and the
// typed getters may be called from another thread while workers decode, but
// returned resource handles must only be used on the main thread. A successful
// initial request owns one reference; additional cache hits each own one too.
class AssetManager final {
public:
    using ReadyCallback = std::function<void(AssetId id, bool ok)>;
    static constexpr AssetId InvalidAsset = 0;

    // Uses engine-owned JobSystem, Renderer and lazily initialized Audio
    // (Audio is only created when a Sound asset is committed).
    explicit AssetManager(Engine& engine, const AssetConfig& config = AssetConfig{});
    // Explicit dependencies for standalone use and headless tests.
    // renderer and/or audio may be nullptr; corresponding asset types then fail.
    AssetManager(JobSystem& jobs, Renderer* renderer, Audio* audio,
                 const AssetConfig& config = AssetConfig{});
    ~AssetManager();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    // Requests an asset from disk. Repeated requests for the same (type, path)
    // share one entry and each acquire a reference. Windows paths are matched
    // case-insensitively with '/' and '\\' treated as equivalent separators.
    // Returns InvalidAsset for an empty path, unsupported type or after Shutdown().
    // A callback for an already-terminal cache hit runs synchronously.
    AssetId Load(AssetType type, const std::string& path, ReadyCallback onReady = {});
    AssetId Load(AssetType type, const std::wstring& path, ReadyCallback onReady = {});

    // Typed convenience loaders (same behavior as Load(type, ...)).
    AssetId LoadBytes(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Bytes, path, std::move(onReady)); }
    AssetId LoadTexture(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Texture, path, std::move(onReady)); }
    AssetId LoadModel(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Mesh, path, std::move(onReady)); }
    AssetId LoadMesh(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Mesh, path, std::move(onReady)); }
    AssetId LoadSound(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Sound, path, std::move(onReady)); }
    AssetId LoadData(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Data, path, std::move(onReady)); }
    AssetId LoadVolumeTexture(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::VolumeTexture, path, std::move(onReady)); }
    AssetId LoadShader(const std::string& path, ReadyCallback onReady = {}) { return Load(AssetType::Shader, path, std::move(onReady)); }

    // Registers an in-memory payload under a caller-chosen key. Duplicate keys
    // act as cache hits and ignore the new bytes. Memory assets cannot be Reload()ed.
    AssetId LoadMemory(AssetType type, const std::string& key, std::vector<uint8_t> bytes,
                       ReadyCallback onReady = {});

    // File-backed lookup. Neither Find() nor FindMemory() acquires a reference;
    // call AddRef() before using an entry after another Release()/UnloadUnused().
    AssetId Find(AssetType type, const std::string& key) const;
    AssetId FindMemory(AssetType type, const std::string& key) const;

    bool IsReady(AssetId id) const { return State(id) == AssetState::Ready; }
    bool IsFailed(AssetId id) const { return State(id) == AssetState::Failed; }
    bool IsLoading(AssetId id) const;
    AssetState State(AssetId id) const;
    AssetInfo Info(AssetId id) const;
    std::string LastError(AssetId id) const;

    // Typed resource accessors. Return invalid/empty values until the asset is Ready.
    const std::vector<uint8_t>* GetBytes(AssetId id) const;
    Renderer::TextureId GetTexture(AssetId id) const;
    Renderer::MeshId GetMesh(AssetId id) const;
    SoundId GetSound(AssetId id) const;
    const DataStore* GetData(AssetId id) const;
    const VolumeTextureData* GetVolumeTexture(AssetId id) const;
    Renderer::VolumeTextureId GetVolumeTextureHandle(AssetId id) const;
    const ShaderData* GetShader(AssetId id) const;

    // Compiles HLSL source from a loaded Shader asset. For .cso/.dxbc assets returns bytecode as-is.
    static ShaderCompileResult CompileShader(const ShaderData& shader, const char* entryPoint, const char* target, bool optimize = true);

    // Commits finished worker decodes on the main thread and dispatches queued
    // loads. Call once per frame (Engine does this before game Update()).
    // Returns the number of assets that reached Ready or Failed in this call.
    size_t Poll();

    // Blocks until this asset reaches Ready or Failed, pumping Poll() meanwhile.
    // Returns true when ready. Useful for loading screens and tests.
    bool WaitUntil(AssetId id);
    // Waits for all currently queued/loading assets.
    void WaitAll();
    AssetId LoadBlocking(AssetType type, const std::string& path, bool* ok = nullptr);

    // Reference accounting. A completed entry with zero references stays cached
    // until explicit removal or LRU pressure. Pending entries cannot be AddRef()ed.
    bool AddRef(AssetId id);
    // Drops one reference. Returns true when this call caused the entry to be
    // evicted (for example because it is now unused and the cache is over budget).
    bool Release(AssetId id);
    // Evicts completed zero-reference entries. Returns the number removed.
    size_t UnloadUnused();
    // Re-reads a file-backed asset in place, keeping its AssetId and references.
    // Only terminal entries can be reloaded; LoadMemory() entries reject Reload().
    bool Reload(AssetId id, ReadyCallback onReady = {});

    AssetStats Stats() const;
    // Cancels queued loads, waits for running jobs, and releases owned resources.
    // Must be called outside a JobSystem worker thread and before the renderer,
    // audio and job system are shut down. Destructor calls Shutdown().
    void Shutdown();

    // Helpers for tools and tests. Return an empty vector for invalid input.
    // Decoded textures use top-left origin RGBA8. Mesh payloads are little-endian.
    static std::vector<uint8_t> EncodeTextureRGBA(int width, int height, const void* rgba);
    static std::vector<uint8_t> EncodeMesh(const Vertex3D* vertices, int vertexCount,
                                           const uint32_t* indices, int indexCount);
    // Encodes a 3D RGBA8 volume (slice-major: z, then y, then x). Returns empty on invalid input.
    static std::vector<uint8_t> EncodeVolumeRGBA(int width, int height, int depth, const void* rgba);

    // Decoders shared with the content-pipeline tools (same code paths as Load()).
    // sourceName supplies the file extension for texture format detection.
    static bool DecodeTextureImage(const void* data, size_t size, const std::string& sourceName,
                                   int& width, int& height, std::vector<uint8_t>& rgba,
                                   std::string* error = nullptr);
    static bool DecodeObj(const void* data, size_t size, std::vector<Vertex3D>& vertices,
                          std::vector<uint32_t>& indices, std::string* error = nullptr);
    static bool DecodeMeshData(const void* data, size_t size, const std::string& sourceName,
                               std::vector<Vertex3D>& vertices, std::vector<uint32_t>& indices,
                               std::string* error = nullptr);
    static bool DecodeVolumeImage(const void* data, size_t size, VolumeTextureData& out,
                                  std::string* error = nullptr);

private:
    struct Entry;
    struct DecodedPayload;
    struct PreparedResource;

    void Init(JobSystem& jobs, Renderer* renderer, Audio* audio, Engine* engine,
              const AssetConfig& config);
    std::shared_ptr<Entry> FindEntry(AssetId id) const;
    AssetId Acquire(AssetType type, const std::string& key, bool fromMemory,
                    std::vector<uint8_t> bytes, bool hasBytes,
                    ReadyCallback onReady);
    void Dispatch();
    void SubmitLoad(const std::shared_ptr<Entry>& entry);
    bool Commit(AssetType type, const std::string& source, DecodedPayload& decoded,
                PreparedResource& out, std::string& error);
    void ReleaseResources(Entry& entry);
    void EvictIfNeeded();
    size_t RemoveEntry(size_t index);
    Audio* ResolveAudio(bool createIfMissing);
    static std::string NormalizeKey(AssetType type, const std::string& key, bool fromMemory);
    static bool DecodePayload(AssetType type, const std::string& key,
                              std::vector<uint8_t>& bytes, DecodedPayload& out,
                              std::string& error);

    JobSystem* m_jobs = nullptr;
    Renderer* m_renderer = nullptr;
    Audio* m_audio = nullptr;
    Engine* m_engine = nullptr;
    AssetConfig m_config;

    mutable std::mutex m_mutex;
    std::vector<std::shared_ptr<Entry>> m_entries; // (AssetId - 1) indexes this vector
    std::unordered_map<std::string, AssetId> m_byKey;
    std::vector<std::shared_ptr<Entry>> m_queue;

    size_t m_cacheBytes = 0;
    uint64_t m_requests = 0;
    uint64_t m_touchCounter = 0;
    uint64_t m_cacheHits = 0;
    uint64_t m_completed = 0;
    uint64_t m_failures = 0;
    uint64_t m_evictions = 0;
    size_t m_inFlight = 0;
    AssetId m_nextId = 1;
    bool m_shutdown = false;
};

} // namespace lightfeather
