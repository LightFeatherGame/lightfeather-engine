#include "lightfeather_assets.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

using namespace lightfeather;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++g_failures;
    }
}

using Bytes = std::vector<uint8_t>;

Bytes MakeBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

std::string AsString(const Bytes* bytes) {
    return bytes ? std::string(bytes->begin(), bytes->end()) : std::string();
}

void WriteFile(const fs::path& path, const Bytes& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
}

void AppendU16(Bytes& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void AppendU32(Bytes& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

Bytes MakeWavPcm16() {
    Bytes out;
    out.insert(out.end(), { 'R', 'I', 'F', 'F' });
    AppendU32(out, 38); // 36 + two bytes of mono sample data
    out.insert(out.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
    AppendU32(out, 16);
    AppendU16(out, 1);      // PCM
    AppendU16(out, 1);      // mono
    AppendU32(out, 48000);  // sample rate
    AppendU32(out, 96000);  // byte rate
    AppendU16(out, 2);      // block align
    AppendU16(out, 16);     // bits per sample
    out.insert(out.end(), { 'd', 'a', 't', 'a' });
    AppendU32(out, 2);
    AppendU16(out, 16384);  // 0.5 in signed 16-bit PCM
    return out;
}

Bytes MakeBmp24() {
    Bytes out(54 + 8, 0);
    out[0] = 'B';
    out[1] = 'M';
    out[2] = static_cast<uint8_t>(out.size());
    out[10] = 54;
    out[14] = 40;
    out[18] = 2;  // width
    out[22] = 1;  // height
    out[26] = 1;  // planes
    out[28] = 24;
    const uint8_t pixels[8] = { 0, 0, 255, 0, 255, 0, 0, 0 }; // bottom-up BGR
    std::copy(pixels, pixels + 8, out.begin() + 54);
    return out;
}

Bytes MakeTga24(bool rle, bool truncateRle) {
    Bytes out(18, 0);
    out[2] = rle ? 10 : 2;
    out[12] = 2;
    out[14] = 1;
    out[16] = 24;
    out[17] = 0x20; // top-left origin
    if (rle) {
        out.push_back(0x81); // two-pixel run, stored once
        out.insert(out.end(), { 0, 0, 255 });
        if (truncateRle) out.pop_back();
    } else {
        out.insert(out.end(), { 0, 0, 255, 0, 255, 0 });
    }
    return out;
}

bool WaitForManager(AssetManager& assets, const std::function<bool()>& predicate,
                    int attempts = 8000) {
    for (int i = 0; i < attempts; ++i) {
        if (predicate()) return true;
        assets.Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assets.Poll();
    return predicate();
}

AssetConfig TestConfig() {
    AssetConfig config;
    config.maxConcurrentLoads = 2;
    return config;
}

void TestBytesPipelineAndCallbacks(const fs::path& root) {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());
    std::vector<AssetId> ids(5);
    std::vector<std::string> paths;
    std::vector<std::atomic<int>> calls(5);
    std::vector<std::atomic<int>> okFlags(5);
    for (int i = 0; i < 5; ++i) calls[i].store(0);
    for (int i = 0; i < 5; ++i) okFlags[i].store(0);
    for (int i = 0; i < 5; ++i) {
        const fs::path path = root / ("bytes" + std::to_string(i) + ".bin");
        WriteFile(path, MakeBytes("payload-" + std::to_string(i)));
        paths.push_back(path.generic_string());
        ids[static_cast<size_t>(i)] = assets.Load(AssetType::Bytes, paths.back(),
            [&, i](AssetId id, bool ok) {
                Check(id == ids[static_cast<size_t>(i)], "callback receives requested id");
                calls[static_cast<size_t>(i)].fetch_add(1);
                okFlags[static_cast<size_t>(i)].store(ok ? 1 : 0);
            });
    }
    const AssetStats queued = assets.Stats();
    Check(queued.total == 5 && queued.loading == 5, "five assets enter the queue");
    Check(queued.inFlight >= 1 && queued.inFlight <= 2, "maxConcurrentLoads limits submitted worker jobs");
    Check(queued.requests == 5 && queued.completed == 0, "request counters track new loads");

    Check(WaitForManager(assets, [&]() { return assets.Stats().ready == 5; }),
          "all byte assets complete through Poll");
    for (int i = 0; i < 5; ++i) {
        const AssetId id = ids[static_cast<size_t>(i)];
        Check(assets.IsReady(id) && !assets.IsFailed(id), "byte asset is ready");
        Check(assets.State(id) == AssetState::Ready, "State reports Ready");
        Check(assets.GetBytes(id) && AsString(assets.GetBytes(id)) == "payload-" + std::to_string(i),
              "byte payload survives worker-to-main handoff");
        Check(calls[static_cast<size_t>(i)].load() == 1, "ready callback fires exactly once");
        Check(okFlags[static_cast<size_t>(i)].load() == 1, "ready callback reports success");
        const AssetInfo info = assets.Info(id);
        Check(info.id == id && info.type == AssetType::Bytes && info.key == paths[static_cast<size_t>(i)],
              "AssetInfo preserves identity and source path");
        Check(info.references == 1 && !info.fromMemory, "new file asset owns one reference");
        Check(info.cachedBytes == std::strlen(("payload-" + std::to_string(i)).c_str()),
              "byte entry reports cached payload size");
    }
    const AssetStats done = assets.Stats();
    Check(done.ready == 5 && done.loading == 0 && done.failed == 0, "terminal stats after load");
    Check(done.inFlight == 0 && done.pendingCommits == 0, "worker and commit queues drain");
    Check(done.completed == 5 && done.cacheBytes == 5u * 9u, "completion and cache counters");
    Check(assets.Poll() == 0, "empty Poll is a no-op");
    Check(assets.GetTexture(ids[0]) == Renderer::InvalidTexture, "wrong-type texture getter is invalid");
    Check(assets.GetMesh(ids[0]) == Renderer::InvalidMesh, "wrong-type mesh getter is invalid");
    Check(assets.GetSound(ids[0]) == Audio::InvalidSound, "wrong-type sound getter is invalid");
    Check(assets.GetData(ids[0]) == nullptr, "wrong-type data getter is null");
}

void TestSharingReferencesAndUnload(const fs::path& root) {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());
    const fs::path path = root / "shared" / "Case.TXT";
    WriteFile(path, MakeBytes("shared"));
    const std::string key = path.generic_string();
    std::string alternate = key;
    for (char& c : alternate) {
        if (c == '/') c = '\\';
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    std::atomic<int> firstCalls{ 0 };
    std::atomic<int> secondCalls{ 0 };
    const AssetId first = assets.Load(AssetType::Bytes, key, [&](AssetId, bool ok) {
        ++firstCalls;
        Check(ok, "first shared callback succeeds");
    });
    const AssetId second = assets.Load(AssetType::Bytes, alternate, [&](AssetId id, bool ok) {
        ++secondCalls;
        Check(id == first && ok, "second shared callback succeeds with same id");
    });
    Check(first != AssetManager::InvalidAsset && first == second, "path case/separators share a cache key");
    Check(assets.Stats().requests == 2 && assets.Stats().cacheHits == 1,
          "second request is a cache hit");
    Check(assets.Info(first).references == 2, "each cache hit acquires a reference");
    Check(!assets.AddRef(first), "loading entries reject AddRef");
    Check(assets.WaitUntil(first), "shared request becomes ready");
    Check(firstCalls.load() == 1 && secondCalls.load() == 1, "every waiter callback fires once");

    std::atomic<int> syncCalls{ 0 };
    const AssetId third = assets.Load(AssetType::Bytes, key, [&](AssetId id, bool ok) {
        ++syncCalls;
        Check(id == first && ok, "terminal cache hit callback is synchronous and successful");
    });
    Check(third == first && syncCalls.load() == 1, "ready cache hit invokes callback before returning");
    Check(assets.Info(first).references == 3, "synchronous hit still owns a reference");
    const uint64_t completed = assets.Stats().completed;
    Check(!assets.Release(third) && !assets.Release(second) && !assets.Release(first),
          "releasing remaining references keeps an unused entry cached");
    Check(assets.Find(AssetType::Bytes, key) == first, "zero-reference entry remains discoverable");
    Check(assets.Stats().cacheBytes == 6, "unused cache still owns CPU payload bytes");
    Check(assets.Load(AssetType::Bytes, key) == first, "reloading an unused entry reuses it");
    Check(assets.Stats().completed == completed, "cache reuse does not rerun decoding");
    Check(assets.Info(first).references == 1, "cache reuse restores one reference");
    Check(!assets.Release(AssetManager::InvalidAsset), "invalid Release returns false");
    Check(assets.AddRef(first) && assets.Info(first).references == 2, "terminal AddRef succeeds");
    Check(!assets.Release(first) && !assets.Release(first), "last two references are accounted");
    Check(assets.UnloadUnused() == 1, "UnloadUnused removes zero-reference entry");
    Check(assets.Find(AssetType::Bytes, key) == AssetManager::InvalidAsset, "unloaded key leaves index");
    Check(assets.GetBytes(first) == nullptr && assets.Info(first).id == 0, "old handle is invalid after unload");
    Check(assets.Stats().cacheBytes == 0 && assets.Stats().total == 0, "unload clears cache stats");
}

void TestMemoryAssetsAndData(const fs::path& root) {
    (void)root;
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());
    Bytes payload = MakeBytes("memory-payload");
    std::atomic<int> calls{ 0 };
    const AssetId id = assets.LoadMemory(AssetType::Bytes, "Memory\\Name", std::move(payload),
                                         [&](AssetId got, bool ok) {
                                             ++calls;
                                             Check(got == id && ok, "memory callback reports success");
                                         });
    Check(id != AssetManager::InvalidAsset, "memory asset gets a valid id");
    const AssetId duplicate = assets.LoadMemory(AssetType::Bytes, "memory/name", MakeBytes("ignored"));
    Check(duplicate == id, "memory keys use the same normalization");
    Check(assets.Stats().cacheHits == 1 && assets.Info(id).references == 2,
          "duplicate memory load is a cache hit");
    Check(assets.Find(AssetType::Bytes, "Memory\\Name") == AssetManager::InvalidAsset,
          "file lookup does not alias memory entries");
    Check(assets.FindMemory(AssetType::Bytes, "memory/name") == id, "memory lookup finds entry");
    Check(assets.WaitUntil(id) && calls.load() == 1, "duplicate callback fires after ready");
    Check(AsString(assets.GetBytes(id)) == "memory-payload", "first memory payload is retained");
    Check(assets.Info(id).fromMemory && assets.Info(id).key == "Memory\\Name", "memory metadata");
    Check(!assets.Release(duplicate) && !assets.Release(id), "memory references release cleanly");
    Check(assets.UnloadUnused() == 1 && assets.FindMemory(AssetType::Bytes, "Memory\\Name") == 0,
          "memory entry unloads when unused");

    const AssetId json = assets.LoadMemory(AssetType::Data, "settings.json",
        MakeBytes("{\"player\":{\"level\":7,\"name\":\"Ada\"}}"));
    Check(assets.WaitUntil(json), "JSON DataStore asset parses");
    const DataStore* store = assets.GetData(json);
    Check(store && store->GetInt32("player.level", 0) == 7, "parsed JSON keeps typed nested value");
    Check(store && store->GetString("player.name") == "Ada", "parsed JSON keeps nested string");
    const AssetInfo jsonInfo = assets.Info(json);
    Check(jsonInfo.cachedBytes > 0 && assets.Stats().cacheBytes >= jsonInfo.cachedBytes,
          "DataStore arena bytes count toward cache budget");

    const AssetId text = assets.LoadMemory(AssetType::Data, "defaults.cfg", MakeBytes("answer = 42\nflag = true\n"));
    Check(assets.WaitUntil(text) && assets.GetData(text) &&
          assets.GetData(text)->GetInt32("answer") == 42 &&
          assets.GetData(text)->GetBool("flag"), "text DataStore asset parses typed literals");

    const AssetId badJson = assets.LoadMemory(AssetType::Data, "bad.json", MakeBytes("{\"x\":[}"));
    Check(!assets.WaitUntil(badJson) && assets.IsFailed(badJson), "invalid JSON becomes Failed");
    Check(assets.LastError(badJson).find("parse DataStore") != std::string::npos,
          "Data parse failure exposes a useful error");
    Check(assets.GetData(badJson) == nullptr, "failed Data asset has no store");
    const AssetId badBin = assets.LoadMemory(AssetType::Data, "bad.bin", MakeBytes("not-cd-at"));
    Check(!assets.WaitUntil(badBin) && assets.IsFailed(badBin), "invalid binary DataStore fails");

    Check(assets.LoadMemory(AssetType::Bytes, "", MakeBytes("x")) == AssetManager::InvalidAsset,
          "empty memory key is rejected");
    Check(assets.LoadMemory(static_cast<AssetType>(250), "x", MakeBytes("x")) == AssetManager::InvalidAsset,
          "unknown asset type is rejected");
}

void TestFailuresAndLimits(const fs::path& root) {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetConfig config = TestConfig();
    config.maxFileBytes = 8;
    AssetManager assets(jobs, nullptr, nullptr, config);
    std::atomic<int> badCalls{ 0 };
    std::atomic<int> lastOk{ 1 };
    const fs::path oversized = root / "oversized.bin";
    WriteFile(oversized, MakeBytes("123456789"));
    const AssetId tooLarge = assets.Load(AssetType::Bytes, oversized.generic_string(),
        [&](AssetId, bool ok) { ++badCalls; lastOk.store(ok ? 1 : 0); });
    Check(WaitForManager(assets, [&]() { return assets.IsFailed(tooLarge); }),
          "oversized file reaches Failed");
    Check(assets.LastError(tooLarge).find("maxFileBytes") != std::string::npos,
          "oversized file reports configured limit");
    Check(badCalls.load() == 1 && lastOk.load() == 0, "failed callback fires once with false");
    Check(assets.GetBytes(tooLarge) == nullptr, "failed asset has no bytes");

    const AssetId missing = assets.Load(AssetType::Bytes, (root / "missing.bin").generic_string());
    Check(!assets.WaitUntil(missing) && assets.IsFailed(missing), "missing file fails");
    Check(assets.LastError(missing).find("cannot open file") != std::string::npos,
          "missing file reports open failure");

    std::string invalidUtf8(1, static_cast<char>(0xFF));
    const AssetId invalidPath = assets.Load(AssetType::Bytes, invalidUtf8);
    Check(!assets.WaitUntil(invalidPath) && assets.LastError(invalidPath).find("UTF-8") != std::string::npos,
          "invalid UTF-8 path is rejected in the worker");

    const uint64_t requests = assets.Stats().requests;
    Check(assets.Load(AssetType::Bytes, "") == AssetManager::InvalidAsset, "empty file path is rejected");
    Check(assets.Stats().requests == requests, "rejected requests do not change telemetry");
    Check(assets.State(AssetManager::InvalidAsset) == AssetState::Failed, "invalid id reports Failed");
    Check(assets.Info(999999).id == 0 && assets.LastError(999999).empty(), "unknown id yields empty info");
    Check(assets.Stats().failed == 3 && assets.Stats().failures == 3, "failure telemetry counts terminal errors");
}

void TestLruAndBudget(const fs::path& root) {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetConfig config = TestConfig();
    config.maxCacheBytes = 8;
    AssetManager assets(jobs, nullptr, nullptr, config);
    auto load8 = [&](const std::string& name) {
        const fs::path path = root / name;
        WriteFile(path, MakeBytes("12345678"));
        const AssetId id = assets.LoadBlocking(AssetType::Bytes, path.generic_string());
        Check(id != 0 && assets.IsReady(id), "budget test asset loads");
        return id;
    };

    const AssetId a = load8("lru-a.bin");
    Check(!assets.Release(a), "releasing under budget keeps first entry cached");
    const AssetId b = load8("lru-b.bin");
    Check(assets.Find(AssetType::Bytes, (root / "lru-a.bin").generic_string()) == 0,
          "least-recently-used unused entry is evicted over budget");
    Check(assets.IsReady(b) && assets.Stats().cacheBytes == 8 && assets.Stats().evictions == 1,
          "eviction restores cache budget");
    Check(!assets.Release(b), "second entry becomes unused without removal");
    const AssetId c = load8("lru-c.bin");
    Check(assets.Find(AssetType::Bytes, (root / "lru-b.bin").generic_string()) == 0 &&
          assets.IsReady(c) && assets.Stats().evictions == 2,
          "LRU ordering advances across cache cycles");

    Check(!assets.Release(c) && assets.UnloadUnused() == 1 && assets.Stats().cacheBytes == 0,
          "explicit unload clears the last entry before the working-set test");

    const AssetId d = load8("lru-d.bin");
    const AssetId e = load8("lru-e.bin");
    Check(assets.IsReady(d) && assets.IsReady(e) && assets.Stats().cacheBytes == 16,
          "referenced working set may exceed the cache budget");
    Check(assets.Release(d) && assets.Stats().cacheBytes == 8 && assets.Info(d).id == 0,
          "release triggers eviction when the budget is exceeded");
    Check(!assets.Release(e) && assets.Stats().cacheBytes == 8, "cache exactly at budget is retained");
    Check(assets.UnloadUnused() == 1 && assets.Stats().cacheBytes == 0,
          "UnloadUnused clears entries that fitted the budget");
}

void TestReload(const fs::path& root) {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());
    const fs::path path = root / "reload.bin";
    WriteFile(path, MakeBytes("version-1"));
    bool ok = false;
    const AssetId id = assets.LoadBlocking(AssetType::Bytes, path.generic_string(), &ok);
    Check(ok && AsString(assets.GetBytes(id)) == "version-1", "reload fixture starts at version one");

    WriteFile(path, MakeBytes("version-2222"));
    std::atomic<int> calls{ 0 };
    std::atomic<int> callbackOk{ 0 };
    Check(assets.Reload(id, [&](AssetId got, bool result) {
        ++calls;
        callbackOk.store(result ? 1 : 0);
        Check(got == id, "reload callback keeps the same id");
    }), "terminal file asset accepts Reload");
    Check(!assets.Reload(id), "Reload is rejected while a reload is in flight");
    Check(assets.WaitUntil(id), "reloaded asset becomes ready");
    Check(AsString(assets.GetBytes(id)) == "version-2222" && assets.Info(id).references == 1,
          "reload replaces payload in place without changing references");
    Check(calls.load() == 1 && callbackOk.load() == 1, "reload callback reports success once");
    const uint64_t completedAfterSuccess = assets.Stats().completed;

    fs::remove(path);
    Check(assets.Reload(id, [&](AssetId, bool result) {
        callbackOk.store(result ? 1 : 0);
        ++calls;
    }), "missing file can still be requested for Reload");
    Check(!assets.WaitUntil(id) && assets.IsFailed(id) && assets.GetBytes(id) == nullptr,
          "failed reload removes the stale usable payload");
    Check(calls.load() == 2 && callbackOk.load() == 0, "failed reload invokes callback with false");
    Check(assets.Stats().completed == completedAfterSuccess && assets.Stats().failures == 1,
          "failed reload is counted without a completion");
    Check(assets.Info(id).references == 1, "failed reload retains its reference and id");

    WriteFile(path, MakeBytes("version-3"));
    Check(assets.Reload(id) && assets.WaitUntil(id) && AsString(assets.GetBytes(id)) == "version-3",
          "failed asset recovers on a later Reload");

    const AssetId memory = assets.LoadMemory(AssetType::Bytes, "cannot-reload", MakeBytes("memory"));
    Check(assets.WaitUntil(memory) && !assets.Reload(memory), "memory assets reject Reload");
}

void TestTexturesAndMeshes(const fs::path& root) {
    (void)root;
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());
    const uint8_t pixels[8] = { 255, 0, 0, 255, 0, 255, 0, 128 };
    const Bytes raw = AssetManager::EncodeTextureRGBA(2, 1, pixels);
    Check(raw.size() == 20, "LFRG encoder writes header and four RGBA bytes per pixel");
    Check(AssetManager::EncodeTextureRGBA(0, 1, pixels).empty(), "LFRG rejects zero width");
    Check(AssetManager::EncodeTextureRGBA(1, 16385, pixels).empty(), "LFRG rejects oversized height");
    Check(AssetManager::EncodeTextureRGBA(1, 1, nullptr).empty(), "LFRG rejects null pixels");

    const AssetId rawId = assets.LoadMemory(AssetType::Texture, "pixels.lfrg", raw);
    Check(!assets.WaitUntil(rawId) && assets.LastError(rawId) == "renderer is not initialized",
          "valid LFRG decodes on worker and fails only at renderer commit");
    Check(assets.GetTexture(rawId) == Renderer::InvalidTexture, "failed texture has no handle");

    const AssetId badMagic = assets.LoadMemory(AssetType::Texture, "pixels.unknown", Bytes(64, 0));
    Check(!assets.WaitUntil(badMagic) && assets.LastError(badMagic).find("unsupported texture") != std::string::npos,
          "unknown texture bytes are not misdetected as TGA");

    Bytes shortRgba = raw;
    shortRgba.resize(4);
    const AssetId truncatedRgba = assets.LoadMemory(AssetType::Texture, "short.lfrg", std::move(shortRgba));
    Check(!assets.WaitUntil(truncatedRgba) && assets.LastError(truncatedRgba) == "truncated LFRG header",
          "short LFRG magic is diagnosed as a truncated header");

    const AssetId bmpId = assets.LoadMemory(AssetType::Texture, "pixels.bmp", MakeBmp24());
    Check(!assets.WaitUntil(bmpId) && assets.LastError(bmpId) == "renderer is not initialized",
          "24-bit bottom-up BMP decodes on worker");
    Bytes shortBmp = MakeBmp24();
    shortBmp.pop_back();
    const AssetId badBmp = assets.LoadMemory(AssetType::Texture, "short.bmp", std::move(shortBmp));
    Check(!assets.WaitUntil(badBmp) && assets.LastError(badBmp) == "truncated BMP pixel data",
          "truncated BMP pixel data is rejected");

    const AssetId tgaId = assets.LoadMemory(AssetType::Texture, "pixels.tga", MakeTga24(false, false));
    Check(!assets.WaitUntil(tgaId) && assets.LastError(tgaId) == "renderer is not initialized",
          "uncompressed 24-bit TGA decodes on worker");
    const AssetId rleTga = assets.LoadMemory(AssetType::Texture, "rle.tga", MakeTga24(true, false));
    Check(!assets.WaitUntil(rleTga) && assets.LastError(rleTga) == "renderer is not initialized",
          "RLE TGA decodes on worker");
    const AssetId badTga = assets.LoadMemory(AssetType::Texture, "bad-rle.tga", MakeTga24(true, true));
    Check(!assets.WaitUntil(badTga) && assets.LastError(badTga) == "truncated TGA RLE data",
          "truncated TGA RLE packet is rejected");

    const Vertex3D vertices[3] = {
        { -0.5f, -0.5f, 0.0f, 0, 0, 1, 1, 0, 0, 1 },
        {  0.0f,  0.5f, 0.0f, 0, 0, 1, 0, 1, 0, 1 },
        {  0.5f, -0.5f, 0.0f, 0, 0, 1, 0, 0, 1, 1 },
    };
    const uint32_t indices[3] = { 0, 1, 2 };
    Bytes mesh = AssetManager::EncodeMesh(vertices, 3, indices, 3);
    Check(mesh.size() == 20 + 3 * sizeof(Vertex3D) + 3 * sizeof(uint32_t),
          "LFMH encoder uses the packed 10-float Vertex3D layout");
    Check(AssetManager::EncodeMesh(vertices, 3, indices, 2).empty(), "LFMH rejects non-triangle index count");
    Check(AssetManager::EncodeMesh(nullptr, 3, indices, 3).empty() && AssetManager::EncodeMesh(vertices, 0, indices, 3).empty(),
          "LFMH rejects invalid counts and pointers");

    const AssetId meshId = assets.LoadMemory(AssetType::Mesh, "triangle.lfmesh", mesh);
    Check(!assets.WaitUntil(meshId) && assets.LastError(meshId) == "renderer is not initialized",
          "valid mesh decodes on worker and waits for renderer");
    Bytes corrupt = mesh;
    corrupt.back() ^= 0x40;
    const AssetId badCrc = assets.LoadMemory(AssetType::Mesh, "bad-crc.lfmesh", std::move(corrupt));
    Check(!assets.WaitUntil(badCrc) && assets.LastError(badCrc) == "mesh CRC32C mismatch",
          "mesh checksum mismatch is rejected");
    const uint32_t badIndex[3] = { 0, 1, 9 };
    const AssetId rangeId = assets.LoadMemory(AssetType::Mesh, "bad-index.lfmesh",
                                               AssetManager::EncodeMesh(vertices, 3, badIndex, 3));
    Check(!assets.WaitUntil(rangeId) && assets.LastError(rangeId) == "mesh index out of range",
          "mesh index outside vertex range is rejected");
    mesh.pop_back();
    const AssetId truncatedMesh = assets.LoadMemory(AssetType::Mesh, "short.lfmesh", std::move(mesh));
    Check(!assets.WaitUntil(truncatedMesh) && assets.LastError(truncatedMesh) == "mesh payload size mismatch",
          "truncated mesh payload is rejected");
    const AssetId wrongMagic = assets.LoadMemory(AssetType::Mesh, "wrong.lfmesh", Bytes(32, 0));
    Check(!assets.WaitUntil(wrongMagic) && assets.LastError(wrongMagic) == "invalid mesh magic",
          "mesh magic is validated before payload decoding");
}

void TestSounds(const fs::path& root) {
    (void)root;
    AudioConfig audioConfig;
    audioConfig.backend = AudioBackend::Offline;
    audioConfig.compressor.enabled = false;
    Audio audio;
    Check(audio.Initialize(audioConfig) && audio.IsOffline(), "offline audio fixture initializes");
    {
        JobSystem jobs(JobSystemConfig{ 2, 0 });
        AssetManager assets(jobs, nullptr, &audio, TestConfig());
        const Bytes wav = MakeWavPcm16();
        const AssetId id = assets.LoadMemory(AssetType::Sound, "blip.wav", wav);
        Check(assets.WaitUntil(id) && assets.IsReady(id), "WAV asset commits through Audio");
        const SoundId sound = assets.GetSound(id);
        Check(sound != Audio::InvalidSound && audio.IsSoundValid(sound), "ready sound maps to a live bank entry");
        const auto voice = audio.PlayVoice(sound);
        Check(voice != Audio::InvalidVoice, "committed sound can be played");
        Check(!assets.Release(id), "releasing sound entry keeps it cached");
        Check(assets.UnloadUnused() == 1 && !audio.IsSoundValid(sound),
              "evicting sound asset destroys its bank entry");

        const AssetId invalid = assets.LoadMemory(AssetType::Sound, "invalid.wav", MakeBytes("not a wave"));
        Check(!assets.WaitUntil(invalid) && assets.LastError(invalid) == "WAV decode failed",
              "invalid WAV is diagnosed during main-thread Audio commit");
        Check(assets.GetSound(invalid) == Audio::InvalidSound, "failed sound has no bank handle");
    }
    {
        JobSystem jobs(JobSystemConfig{ 2, 0 });
        AssetManager assets(jobs, nullptr, nullptr, TestConfig());
        const AssetId id = assets.LoadMemory(AssetType::Sound, "headless.wav", MakeWavPcm16());
        Check(!assets.WaitUntil(id) && assets.LastError(id) == "audio subsystem is not ready",
              "sound without Audio fails gracefully");
    }
}

void TestObjModelAndWicTextures(const fs::path& root) {
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());

    // OBJ model loading (positions + normals + uvs + faces, including quad fan triangulation).
    const std::string obj =
        "# lightfeather obj test\n"
        "o quad\n"
        "v -1 0 -1\n"
        "v  1 0 -1\n"
        "v  1 0  1\n"
        "v -1 0  1\n"
        "vt 0 0\n"
        "vt 1 0\n"
        "vt 1 1\n"
        "vt 0 1\n"
        "vn 0 1 0\n"
        "f 1/1/1 2/2/1 3/3/1 4/4/1\n";
    const fs::path objPath = root / "models" / "quad.obj";
    WriteFile(objPath, MakeBytes(obj));
    const AssetId model = assets.Load(AssetType::Mesh, objPath.generic_string());
    Check(!assets.WaitUntil(model) && assets.LastError(model) == "renderer is not initialized",
          "OBJ model decodes and waits for renderer commit");
    Check(assets.GetMesh(model) == Renderer::InvalidMesh, "decoded OBJ has no renderer handle without renderer");

    // Invalid OBJ should fail during decode (not at renderer commit).
    const fs::path badObj = root / "models" / "bad.obj";
    WriteFile(badObj, MakeBytes("v 1 2\nf 1 2 3\n"));
    const AssetId badModel = assets.Load(AssetType::Mesh, badObj.generic_string());
    Check(!assets.WaitUntil(badModel) && assets.IsFailed(badModel), "invalid OBJ fails");
    Check(assets.LastError(badModel).find("renderer is not initialized") == std::string::npos,
          "invalid OBJ fails at decode, not renderer commit");

    // OBJ without normals/uvs should still decode (normals generated).
    const std::string objNoNormals =
        "v 0 0 0\n"
        "v 1 0 0\n"
        "v 0 1 0\n"
        "f 1 2 3\n";
    const fs::path noNormPath = root / "models" / "tri.obj";
    WriteFile(noNormPath, MakeBytes(objNoNormals));
    const AssetId tri = assets.Load(AssetType::Mesh, noNormPath.generic_string());
    Check(!assets.WaitUntil(tri) && assets.LastError(tri) == "renderer is not initialized",
          "OBJ without normals/uvs decodes (normals generated)");

    // Negative indices and v//vn form.
    const std::string objNegative =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\nf -3//-1 -2//-1 -1//-1\n";
    const AssetId neg = assets.LoadMemory(AssetType::Mesh, "neg.obj", MakeBytes(objNegative));
    Check(!assets.WaitUntil(neg) && assets.LastError(neg) == "renderer is not initialized",
          "OBJ negative indices and v//vn decode");

    // WIC texture path: BMP content with .png extension is decoded via WIC/content sniff.
    const fs::path bmpAsPng = root / "textures" / "probe.png";
    WriteFile(bmpAsPng, MakeBmp24());
    const AssetId wicTex = assets.Load(AssetType::Texture, bmpAsPng.generic_string());
    Check(!assets.WaitUntil(wicTex) && assets.LastError(wicTex) == "renderer is not initialized",
          "WIC texture decode path decodes image content");

    const fs::path jpgNamed = root / "textures" / "probe.jpg";
    WriteFile(jpgNamed, MakeBmp24());
    const AssetId jpgTex = assets.Load(AssetType::Texture, jpgNamed.generic_string());
    Check(!assets.WaitUntil(jpgTex) && assets.LastError(jpgTex) == "renderer is not initialized",
          "jpg-named BMP content decodes via WIC/fallback");
}

void TestVolumeTextures(const fs::path& root) {
    (void)root;
    JobSystem jobs(JobSystemConfig{ 2, 0 });
    AssetManager assets(jobs, nullptr, nullptr, TestConfig());

    const uint8_t voxels[2 * 2 * 2 * 4] = {
        255, 0, 0, 255,  0, 255, 0, 255,
        0, 0, 255, 255,  255, 255, 255, 255,
        10, 20, 30, 255, 40, 50, 60, 255,
        70, 80, 90, 255, 100, 110, 120, 255,
    };
    const Bytes encoded = AssetManager::EncodeVolumeRGBA(2, 2, 2, voxels);
    Check(encoded.size() == 20 + sizeof(voxels), "LFV3 encoder writes header + RGBA payload");
    Check(AssetManager::EncodeVolumeRGBA(0, 2, 2, voxels).empty(), "LFV3 rejects invalid dimensions");
    Check(AssetManager::EncodeVolumeRGBA(2, 2, 2, nullptr).empty(), "LFV3 rejects null pixels");

    const AssetId vol = assets.LoadMemory(AssetType::VolumeTexture, "fog.lfv3", encoded);
    Check(assets.WaitUntil(vol) && assets.IsReady(vol), "volume texture loads");
    const VolumeTextureData* data = assets.GetVolumeTexture(vol);
    Check(data && data->width == 2 && data->height == 2 && data->depth == 2, "volume texture dimensions");
    Check(data && data->rgba.size() == sizeof(voxels) && data->rgba[0] == 255 && data->rgba[5] == 255,
          "volume texture payload is preserved");

    Bytes bad = encoded;
    bad[0] ^= 0xFF;
    const AssetId badMagic = assets.LoadMemory(AssetType::VolumeTexture, "bad.lfv3", bad);
    Check(!assets.WaitUntil(badMagic) && assets.LastError(badMagic).find("magic") != std::string::npos,
          "volume texture magic is validated");

    Bytes truncated = encoded;
    truncated.pop_back();
    const AssetId badSize = assets.LoadMemory(AssetType::VolumeTexture, "short.lfv3", truncated);
    Check(!assets.WaitUntil(badSize) && assets.LastError(badSize).find("payload size") != std::string::npos,
          "volume texture payload size is validated");
}

void TestShutdownAndTelemetry(const fs::path& root) {
    std::vector<std::string> paths;
    const Bytes oneMiB(1024u * 1024u, 0x5A);
    for (int i = 0; i < 8; ++i) {
        const fs::path path = root / ("shutdown-" + std::to_string(i) + ".bin");
        WriteFile(path, oneMiB);
        paths.push_back(path.generic_string());
    }
    std::atomic<int> callbacks{ 0 };
    {
        JobSystem jobs(JobSystemConfig{ 2, 0 });
        AssetConfig config = TestConfig();
        config.maxConcurrentLoads = 1;
        AssetManager assets(jobs, nullptr, nullptr, config);
        for (const std::string& path : paths) {
            Check(assets.Load(AssetType::Bytes, path, [&](AssetId, bool) { ++callbacks; }) != 0,
                  "shutdown fixture queues asset");
        }
        Check(assets.Stats().inFlight == 1, "single-slot queue submits one worker job");
        assets.Shutdown();
        assets.Shutdown();
        const AssetStats stats = assets.Stats();
        Check(stats.total == 0 && stats.inFlight == 0 && stats.cacheBytes == 0,
              "Shutdown clears queued, running and cached entries");
        Check(assets.Load(AssetType::Bytes, paths[0]) == AssetManager::InvalidAsset,
              "Shutdown rejects later requests");
        Check(assets.LoadMemory(AssetType::Bytes, "after", MakeBytes("x")) == AssetManager::InvalidAsset,
              "Shutdown rejects later memory requests");
        Check(callbacks.load() == 0, "Shutdown discards uncommitted callbacks");
        Check(jobs.IsRunning(), "AssetManager shutdown leaves caller-owned JobSystem running");
    }

    {
        JobSystem jobs(JobSystemConfig{ 1, 0 });
        AssetConfig config = TestConfig();
        config.maxConcurrentLoads = 1;
        AssetManager assets(jobs, nullptr, nullptr, config);
        const Bytes smallPayload = MakeBytes("telemetry");
        for (int i = 0; i < 24; ++i) {
            const fs::path path = root / ("telemetry-" + std::to_string(i) + ".bin");
            WriteFile(path, smallPayload);
            assets.Load(AssetType::Bytes, path.generic_string());
        }
        bool limitHeld = true;
        const bool finished = WaitForManager(assets, [&]() {
            const AssetStats stats = assets.Stats();
            if (stats.inFlight > 1) limitHeld = false;
            return stats.ready == 24;
        });
        Check(finished && limitHeld, "Stats is safe to poll while the single worker executes");
        Check(assets.Stats().completed == 24 && assets.Stats().loading == 0,
              "telemetry converges after parallel polling");
    }
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() /
        ("lightfeather_assets_test_" + std::to_string(GetCurrentProcessId()) + "_" +
         std::to_string(static_cast<unsigned long long>(
             std::chrono::high_resolution_clock::now().time_since_epoch().count())));
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) {
        std::cerr << "cannot create test directory: " << root.string() << "\n";
        return 100;
    }

    TestBytesPipelineAndCallbacks(root);
    TestSharingReferencesAndUnload(root);
    TestMemoryAssetsAndData(root);
    TestFailuresAndLimits(root);
    TestLruAndBudget(root);
    TestReload(root);
    TestTexturesAndMeshes(root);
    TestObjModelAndWicTextures(root);
    TestVolumeTextures(root);
    TestSounds(root);
    TestShutdownAndTelemetry(root);

    fs::remove_all(root, ec);
    std::cout << "asset manager: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
