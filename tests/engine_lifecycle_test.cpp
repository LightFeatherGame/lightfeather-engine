#include "lightfeather_engine.h"
#include <atomic>

namespace {

class QuitImmediately final : public lightfeather::IGame {
public:
    void Initialize(lightfeather::Engine& engine) override {
        m_engine = &engine;
        m_arenaValid = engine.FrameArena().IsValid();
        auto& assets = engine.Assets();
        m_assetId = assets.LoadMemory(lightfeather::AssetType::Bytes, "lifecycle-probe",
                                      std::vector<uint8_t>{ 0x4C, 0x46, 0x41 });
        m_assetsAvailable = engine.HasAssets() && m_assetId != lightfeather::AssetManager::InvalidAsset;
        m_window = engine.Window();
        auto& jobs = engine.Jobs();
        std::atomic<uint64_t> sum{ 0 };
        jobs.ParallelFor(size_t{ 4096 }, size_t{ 64 }, [&sum](size_t i) {
            sum.fetch_add(i, std::memory_order_relaxed);
        });
        lightfeather::JobHandle probe = jobs.Submit([]() {});
        probe.Wait();
        m_jobsWorked = engine.HasJobSystem() && probe.IsDone() &&
                       sum.load(std::memory_order_relaxed) == (4095ull * 4096ull / 2ull);
        auto& renderer = engine.GetRenderer();
        const lightfeather::Vertex3D vertices[] = {
            { -0.5f, -0.5f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f },
            {  0.0f,  0.5f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f },
            {  0.5f, -0.5f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f },
        };
        const uint32_t indices[] = { 0, 1, 2 };
        auto& audio = engine.GetAudio();
        bool audioReady = engine.HasAudio() && audio.IsOffline() && audio.IsReady();
        if (audioReady) {
            const float samples[2] = { 0.1f, 0.1f };
            const auto sound = audio.CreateSound(samples, 1, 2, 48000);
            const auto voice = audio.PlayVoice(sound);
            float block[2] = {};
            audioReady = sound != lightfeather::Audio::InvalidSound &&
                         voice != lightfeather::Audio::InvalidVoice &&
                         audio.RenderOffline(block, 1) &&
                         block[0] > 0.099f && block[0] < 0.101f;
        }
        m_audioWorked = audioReady;
        const auto mesh = renderer.CreateMesh(vertices, 3, indices, 3);
        if (mesh == lightfeather::Renderer::InvalidMesh) return;

        lightfeather::Render3DParams scene;
        scene.pointLightCount = 1;
        scene.pointLights[0].position = lightfeather::Vec3{ 0.0f, 1.0f, -2.0f };
        scene.pointLights[0].color = lightfeather::Color{ 0.3f, 0.6f, 1.0f, 1.0f };
        scene.pointLights[0].intensity = 2.0f;
        scene.pointLights[0].range = 8.0f;
        const uint32_t drawsBefore = renderer.Stats().meshDraws;
        renderer.Begin3D(scene);
        lightfeather::MaterialParams reflectiveMaterial;
        reflectiveMaterial.reflectivity = 0.75f;
        reflectiveMaterial.roughness = 0.2f;
        renderer.DrawMesh(mesh, lightfeather::Mat4{},
                          lightfeather::Color{ 1.0f, 1.0f, 1.0f, 1.0f }, reflectiveMaterial);
        renderer.End3D();
        m_graphicsInitialized = renderer.Stats().meshDraws > drawsBefore;
    }

    void OnResize(int, int) override {}
    void Update(float, lightfeather::Input&) override {
        if (!m_engine) return;
        ++m_updateFrames;
        const auto* assetBytes = m_engine->Assets().GetBytes(m_assetId);
        if (assetBytes && assetBytes->size() == 3 && (*assetBytes)[0] == 0x4C &&
            (*assetBytes)[1] == 0x46 && (*assetBytes)[2] == 0x41) {
            m_assetsWorked = true;
        }
        auto& arena = m_engine->FrameArena();
        auto* value = arena.AllocateArray<uint64_t>();
        if (value) {
            *value = 0x4C49474854464541ull;
            m_frameArenaWorked = m_arenaValid && *value == 0x4C49474854464541ull &&
                                 arena.AllocationCount() == 1 && arena.Used() >= sizeof(uint64_t);
        }
    }
    void Render(lightfeather::Renderer&) override {}
    bool WantsQuit() const override { return m_assetsWorked || m_updateFrames >= 5000; }

    HWND Window() const { return m_window; }
    bool GraphicsInitialized() const { return m_graphicsInitialized; }
    bool JobsWorked() const { return m_jobsWorked; }
    bool FrameArenaWorked() const { return m_frameArenaWorked; }
    bool AudioWorked() const { return m_audioWorked; }
    bool AssetsWorked() const { return m_assetsAvailable && m_assetsWorked; }

private:
    lightfeather::Engine* m_engine = nullptr;
    HWND m_window = nullptr;
    bool m_graphicsInitialized = false;
    bool m_jobsWorked = false;
    bool m_arenaValid = false;
    bool m_frameArenaWorked = false;
    bool m_audioWorked = false;
    bool m_assetsAvailable = false;
    bool m_assetsWorked = false;
    uint32_t m_updateFrames = 0;
    lightfeather::AssetId m_assetId = lightfeather::AssetManager::InvalidAsset;
};

} // namespace

int main() {
    lightfeather::EngineConfig config;
    config.windowTitle = L"LightFeather lifecycle test";
    config.windowClass = L"LightFeatherEngineLifecycleTestWindow";
    config.audio.backend = lightfeather::AudioBackend::Offline;
    config.audio.masterGain = 1.0f;
    config.audio.compressor.enabled = false;

    lightfeather::Engine engine(config);
    for (int run = 0; run < 2; ++run) {
        QuitImmediately game;
        if (engine.Run(game) != 0) return 1;
        if (!game.Window() || IsWindow(game.Window())) return 2;
        if (engine.Window() != nullptr) return 3;
        if (!game.GraphicsInitialized()) return 4;
        if (!game.JobsWorked() || engine.HasJobSystem()) return 5;
        if (!game.AudioWorked() || engine.HasAudio()) return 7;
        if (!game.AssetsWorked() || engine.HasAssets()) return 8;
        if (!game.FrameArenaWorked() || !engine.FrameArena().IsValid() ||
            engine.FrameArena().AllocationCount() != 1 ||
            engine.FrameArena().Used() < sizeof(uint64_t)) return 6;
    }

    return 0;
}
