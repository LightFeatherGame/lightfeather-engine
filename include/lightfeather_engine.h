#pragma once
#include "lightfeather_assets.h"
#include "lightfeather_audio.h"
#include "lightfeather_input.h"
#include "lightfeather_jobs.h"
#include "lightfeather_memory.h"
#include "lightfeather_renderer.h"
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>

// ------------------------------------------------------------
// LightFeather Engine - core (window, game loop, subsystems)
// Knows nothing about any specific game: games implement IGame.
// ------------------------------------------------------------
namespace lightfeather {

class Engine;

class IGame {
public:
    virtual ~IGame() = default;
    virtual void Initialize(Engine& engine) = 0;
    virtual void OnResize(int width, int height) = 0;
    virtual void Update(float dt, Input& input) = 0;
    virtual void Render(Renderer& renderer) = 0;
    virtual bool WantsQuit() const = 0;
};

struct EngineConfig {
    // Default Win32 window parameters used when no explicit configuration is provided.
    static constexpr const wchar_t* kDefaultWindowTitle = L"LightFeather Engine";
    static constexpr const wchar_t* kDefaultWindowClass = L"LightFeatherEngineWindow";
    static constexpr int kDefaultWidth = 960;  // client area width in pixels
    static constexpr int kDefaultHeight = 720; // client area height in pixels
    static constexpr float kDefaultMaxDeltaTime = 0.1f;
    static constexpr float kDefaultTimeScale = 1.0f;
    static constexpr float kDefaultFixedTimeStep = 0.0f; // 0 = variable timestep
    // Per-frame scratch arena: reserves address space, commits pages on demand.
    static constexpr size_t kDefaultFrameArenaReserveBytes = 64u * 1024u * 1024u;
    static constexpr size_t kDefaultFrameArenaInitialCommitBytes = 64u * 1024u;

    std::wstring windowTitle = kDefaultWindowTitle;
    std::wstring windowClass = kDefaultWindowClass;
    int width = kDefaultWidth;
    int height = kDefaultHeight;
    float maxDeltaTime = kDefaultMaxDeltaTime; // clamp for breakpoints/modal stalls
    // Scales DeltaTime() passed to Update (0 pauses simulation time, 1 = normal).
    // UnscaledDeltaTime() and FPS are based on real frame time.
    float timeScale = kDefaultTimeScale;
    // Fixed simulation step in seconds (e.g. 1/60). 0 disables fixed stepping and
    // Update() receives scaled frame delta once per frame.
    float fixedTimeStep = kDefaultFixedTimeStep;
    bool pauseWhenMinimized = true;
    bool pauseWhenUnfocused = false;

    // Worker pool is created lazily by Engine::Jobs(), so games that do not
    // use jobs pay no thread or memory cost.
    JobSystemConfig jobs;
    AudioConfig audio;
    AssetConfig assets;
    size_t frameArenaReserveBytes = kDefaultFrameArenaReserveBytes;
    size_t frameArenaInitialCommitBytes = kDefaultFrameArenaInitialCommitBytes;
};

// ------------------------------------------------------------
// Latency markers + stats (Reflex-style).
// The engine brackets input sampling, simulation and present with
// markers, and optionally waits on the swap chain before sampling
// input so the CPU stays as close to the GPU as possible.
// A real NVIDIA Reflex backend can be plugged in later: the SDK is
// proprietary and requires NVIDIA's closed runtime, but it uses the
// same marker/sleep shape exposed here.
// ------------------------------------------------------------
enum class LatencyMarker : int {
    InputSample = 0,
    SimulationStart,
    SimulationEnd,
    RenderSubmitStart,
    RenderSubmitEnd,
    PresentStart,
    PresentEnd,
    Count
};

struct LatencyStats {
    uint64_t frameId = 0;
    float frameMs = 0.0f;          // whole frame (CPU)
    float waitMs = 0.0f;           // frame start -> input sample (swap chain / pacing wait)
    float inputPumpMs = 0.0f;      // input sample -> simulation start (message pump + input)
    float simulationMs = 0.0f;     // game update
    float renderSubmitMs = 0.0f;   // game rendering and command submission before DXGI Present
    float presentMs = 0.0f;        // DXGI Present call (may include vsync wait)
    float renderMs = 0.0f;         // legacy: render submit + present
    float inputToPresentMs = 0.0f; // sampled input -> frame presented
    float averageFrameMs = 0.0f;
    float averageLatencyMs = 0.0f;
};

class LatencyContext {
public:
    LatencyContext();
    void BeginFrame();
    void SetMarker(LatencyMarker marker);
    void EndFrame();
    void SetLowLatency(bool enabled) { m_lowLatency = enabled; }
    bool IsLowLatency() const { return m_lowLatency; }
    LatencyStats GetStats() const { return m_stats; }
    double NowMs() const;

private:
    static constexpr int MarkerCount = (int)LatencyMarker::Count;
    double m_markerTime[MarkerCount] = {};
    double m_frameStart = 0.0;
    uint64_t m_frameId = 0;
    bool m_lowLatency = false;
    double m_ticksToMs = 0.0;
    LatencyStats m_stats;
};

class Engine {
public:
    Engine();
    explicit Engine(const EngineConfig& config);
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    int Run(IGame& game);

    Input& GetInput() { return m_input; }
    const Input& GetInput() const { return m_input; }
    Renderer& GetRenderer() { return m_renderer; }

    // Lazily initializes the engine-owned audio subsystem using m_config.audio.
    // If no render endpoint is available, the object remains uninitialized
    // (IsReady() == false) and the game continues without blocking.
    Audio& GetAudio();
    Audio* TryGetAudio() { return m_audio.get(); }
    const Audio* TryGetAudio() const { return m_audio.get(); }
    bool HasAudio() const { return m_audio != nullptr; }

    // Lazily creates the engine-owned worker pool using m_config.jobs.
    // Main-thread access; the pool is drained and released when Run() exits.
    JobSystem& Jobs();
    JobSystem* TryGetJobSystem() { return m_jobs.get(); }
    const JobSystem* TryGetJobSystem() const { return m_jobs.get(); }
    bool HasJobSystem() const { return m_jobs != nullptr; }

    // Main-thread scratch memory, rewound automatically at the start of every
    // engine frame. Pointers allocated during Update stay valid through Render
    // and are invalidated before the next Update. Allocate here in Update() or
    // Render(), never during Initialize() for per-frame data.
    LinearArena& FrameArena() { return m_frameArena; }
    const LinearArena& FrameArena() const { return m_frameArena; }

    // Lazily creates the engine-owned asset manager on top of Jobs(), Renderer
    // and Audio (Audio is initialized only when a Sound asset is committed).
    // Completed loads are committed on the main thread each TickFrame(); call
    // Poll() manually inside a blocking loading screen if needed.
    AssetManager& Assets();
    AssetManager* TryGetAssets() { return m_assets.get(); }
    const AssetManager* TryGetAssets() const { return m_assets.get(); }
    bool HasAssets() const { return m_assets != nullptr; }

    int Width() const { return m_width; }
    int Height() const { return m_height; }
    HWND Window() const { return m_hwnd; }

    void SetRelativeMouse(bool enable) { m_input.EnableRelativeMouse(m_hwnd, enable); }
    void SetWindowTitle(const std::wstring& title);
    void RequestResize(int width, int height);
    void RequestQuit() { Stop(); }
    bool IsFocused() const { return m_focused; }
    bool IsMinimized() const { return m_minimized; }
    bool IsPaused() const {
        return (m_config.pauseWhenMinimized && m_minimized) ||
               (m_config.pauseWhenUnfocused && !m_focused);
    }
    void SetPauseWhenMinimized(bool enabled) { m_config.pauseWhenMinimized = enabled; }
    void SetPauseWhenUnfocused(bool enabled) { m_config.pauseWhenUnfocused = enabled; }

    // Time scaling. 1 = normal, 0 = pause simulation time, 0.5 = slow motion.
    // Affects DeltaTime() and fixed-step accumulation; UnscaledDeltaTime() is real time.
    void SetTimeScale(float scale);
    float TimeScale() const { return m_config.timeScale; }

    // Fixed simulation step in seconds (e.g. 1.0f/60.0f). 0 disables fixed stepping.
    void SetFixedTimeStep(float seconds);
    float FixedTimeStep() const { return m_config.fixedTimeStep; }

    float DeltaTime() const { return m_deltaTime; }
    float UnscaledDeltaTime() const { return m_unscaledDeltaTime; }
    double TotalTime() const { return m_totalTime; }
    uint64_t FrameCount() const { return m_frameCount; }
    float FPS() const { return m_fps; }
    void SetMaxDeltaTime(float seconds);
    float MaxDeltaTime() const { return m_config.maxDeltaTime; }

    // Borderless fullscreen toggle (keeps current desktop resolution).
    void SetFullscreen(bool enabled);
    bool IsFullscreen() const { return m_fullscreen; }
    void ToggleFullscreen() { SetFullscreen(!m_fullscreen); }

    const EngineConfig& Config() const { return m_config; }

    // Low latency: 1 queued frame + waitable swap chain pacing.
    void SetLowLatency(bool enabled);
    void SetVSync(bool enabled) { m_renderer.SetVSync(enabled); }
    bool IsVSync() const { return m_renderer.IsVSync(); }
    void SetPostProcess(const PostProcessParams& params) { m_renderer.SetPostProcess(params); }
    void SetPostProcessPreset(PostProcessPreset preset) { m_renderer.SetPostProcessPreset(preset); }
    PostProcessPreset GetPostProcessPreset() const { return m_renderer.GetPostProcessPreset(); }
    bool IsLowLatency() const { return m_latency.IsLowLatency(); }
    LatencyContext& GetLatency() { return m_latency; }
    const LatencyContext& GetLatency() const { return m_latency; }

    const char* Name() const { return kEngineName; }
    const char* Version() const { return kEngineVersion; }

    // Called by window procedure
    void HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    bool IsRunning() const { return m_running; }
    void Stop() { m_running = false; }

private:
    static constexpr const char* kEngineName = "LightFeather Engine";
    static constexpr const char* kEngineVersion = "1.16.0";
    static constexpr UINT_PTR kPumpTimerId = 1;
    static constexpr UINT kPumpTimerMs = 16;

    bool CreateWindowAndDevice();
    void ShutdownWindowAndDevice();
    void TickFrame();
    bool PumpMessages();
    void UpdateSimulation(float scaledDt);
    float ClampFrameDelta(float rawDt) const;
    void ApplyPendingResize();
    void ShutdownSubsystems();
    static void OnPresentBegin(void* context);
    static void OnPresentEnd(void* context);

    EngineConfig m_config;
    LinearArena m_frameArena;
    HWND m_hwnd = nullptr;
    bool m_windowClassRegistered = false;
    // Current client size; initialized from m_config by the constructors (single source of truth).
    int m_width = 0;
    int m_height = 0;
    int m_pendingWidth = 0;
    int m_pendingHeight = 0;
    bool m_running = true;
    bool m_inModalLoop = false;
    bool m_inTick = false;
    bool m_focused = true;
    bool m_minimized = false;
    bool m_fullscreen = false;

    Input m_input;
    Renderer m_renderer;
    std::unique_ptr<JobSystem> m_jobs;
    std::unique_ptr<Audio> m_audio;
    std::unique_ptr<AssetManager> m_assets;
    LatencyContext m_latency;
    IGame* m_game = nullptr;
    LARGE_INTEGER m_freq = {};
    LARGE_INTEGER m_lastTick = {};
    float m_deltaTime = 0.0f;
    float m_unscaledDeltaTime = 0.0f;
    double m_totalTime = 0.0;
    double m_fixedAccumulator = 0.0;
    uint64_t m_frameCount = 0;
    float m_fps = 0.0f;
    float m_fpsAccum = 0.0f;
    int m_fpsFrames = 0;
    WINDOWPLACEMENT m_windowedPlacement = { sizeof(WINDOWPLACEMENT) };
};

} // namespace lightfeather
