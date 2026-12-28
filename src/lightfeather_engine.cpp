#include "lightfeather_engine.h"
#include <windowsx.h>

namespace lightfeather {
namespace {

// HID usage page/usage for registering raw mouse input:
// Generic Desktop Controls (0x01) -> Mouse (0x02).
constexpr USHORT kHidUsagePageGenericDesktop = 0x01;
constexpr USHORT kHidUsageMouse = 0x02;
constexpr UINT kRawInputDeviceCount = 1;

// Conversion from QueryPerformanceCounter ticks to milliseconds.
constexpr double kMillisecondsPerSecond = 1000.0;

// A zero timestamp means the latency marker has not been recorded this frame.
constexpr double kMarkerUnsetMs = 0.0;

// Exponential moving average weight for smoothed frame/latency statistics.
constexpr float kAverageSmoothingAlpha = 0.1f;
constexpr uint64_t kFirstFrameId = 1;

// Queued frames allowed by DXGI: 1 in low-latency mode, 2 in normal mode.
constexpr unsigned kLowLatencyFrameLatency = 1;
constexpr unsigned kDefaultFrameLatency = 2;

// Simulation dt bounds: negative deltas are clamped; max is configurable.
constexpr float kMinDeltaSeconds = 0.0f;
constexpr float kDefaultMaxDeltaSeconds = 0.1f;
constexpr float kMinMaxDeltaSeconds = 0.001f;
constexpr float kMinFixedTimeStepSeconds = 0.0001f;
constexpr double kFixedStepEpsilon = 1e-9;
constexpr int kMaxFixedStepsPerFrame = 8;
constexpr float kFpsUpdateInterval = 0.25f;
constexpr DWORD kPausedSleepMs = 16;

// Process/loop exit codes.
constexpr int kRunFailure = -1;
constexpr int kRunSuccess = 0;

Engine* g_activeEngine = nullptr;

} // namespace

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_activeEngine) {
        g_activeEngine->HandleMessage(hwnd, msg, wParam, lParam);
    }
    if (msg == WM_XBUTTONDOWN || msg == WM_XBUTTONUP) return TRUE;
    // The window class and CreateWindowExW are Unicode; using the generic
    // DefWindowProc macro in a non-UNICODE build (DefWindowProcA) makes the
    // default WM_SETTEXT handling reinterpret the wide title as ANSI and
    // truncate it after the first character.
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// Both constructors take the initial client size from EngineConfig.
Engine::Engine()
    : m_frameArena(m_config.frameArenaReserveBytes, m_config.frameArenaInitialCommitBytes),
      m_width(m_config.width), m_height(m_config.height) {}

Engine::Engine(const EngineConfig& config)
    : m_config(config),
      m_frameArena(config.frameArenaReserveBytes, config.frameArenaInitialCommitBytes),
      m_width(config.width), m_height(config.height) {}

Engine::~Engine() {
    if (m_assets) m_assets->Shutdown();
    m_assets.reset();
    m_audio.reset();
    m_jobs.reset();
}

Audio& Engine::GetAudio() {
    if (!m_audio) {
        m_audio = std::make_unique<Audio>();
        m_audio->Initialize(m_config.audio);
    }
    return *m_audio;
}

JobSystem& Engine::Jobs() {
    if (!m_jobs) m_jobs = std::make_unique<JobSystem>(m_config.jobs);
    return *m_jobs;
}

AssetManager& Engine::Assets() {
    if (!m_assets) m_assets = std::make_unique<AssetManager>(*this, m_config.assets);
    return *m_assets;
}

bool Engine::CreateWindowAndDevice() {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    // Win32 encodes system-color brushes as (COLOR_* + 1).
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = m_config.windowClass.c_str();

    if (!RegisterClassExW(&wc)) {
        const DWORD err = GetLastError();
        if (err != ERROR_CLASS_ALREADY_EXISTS) {
            MessageBoxW(nullptr, L"Failed to register window class.", m_config.windowTitle.c_str(),
                MB_ICONERROR | MB_OK);
            return false;
        }
        // Class already registered (e.g. previous engine instance) - reuse it.
    } else {
        m_windowClassRegistered = true;
    }

    RECT rc = { 0, 0, m_width, m_height };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;

    m_hwnd = CreateWindowExW(
        0, m_config.windowClass.c_str(), m_config.windowTitle.c_str(),
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, winW, winH,
        nullptr, nullptr, wc.hInstance, nullptr);

    if (!m_hwnd) {
        MessageBoxW(nullptr, L"Failed to create window.", m_config.windowTitle.c_str(),
            MB_ICONERROR | MB_OK);
        return false;
    }

    ShowWindow(m_hwnd, SW_SHOW);
    UpdateWindow(m_hwnd);

    m_input.SetWindowHandle(m_hwnd);

    // Raw mouse input: precise deltas for pointer-lock/FPS control.
    RAWINPUTDEVICE rid = {};
    rid.usUsagePage = kHidUsagePageGenericDesktop;
    rid.usUsage = kHidUsageMouse;
    rid.dwFlags = 0;
    rid.hwndTarget = m_hwnd;
    RegisterRawInputDevices(&rid, kRawInputDeviceCount, sizeof(rid));

    if (!m_renderer.Initialize(m_hwnd, m_width, m_height)) {
        MessageBoxW(nullptr, L"Failed to initialize DirectX 11 renderer.", m_config.windowTitle.c_str(),
            MB_ICONERROR | MB_OK);
        return false;
    }

    return true;
}

void Engine::ShutdownWindowAndDevice() {
    m_renderer.SetPresentCallbacks(nullptr, nullptr, nullptr);
    m_renderer.Shutdown();

    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }

    if (m_windowClassRegistered &&
        UnregisterClassW(m_config.windowClass.c_str(), GetModuleHandleW(nullptr))) {
        m_windowClassRegistered = false;
    }
}

void Engine::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CLOSE:
        Stop();
        DestroyWindow(hwnd);
        return;
    case WM_DESTROY:
        if (hwnd == m_hwnd) m_hwnd = nullptr;
        Stop();
        return;

    // --- Keyboard ---
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wParam < Input::KeyCount) m_input.OnKeyDown((uint32_t)wParam);
        return;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wParam < Input::KeyCount) m_input.OnKeyUp((uint32_t)wParam);
        return;

    // --- Character input ---
    case WM_CHAR:
        m_input.OnChar((wchar_t)wParam);
        return;

    // --- Mouse ---
    case WM_LBUTTONDOWN: m_input.OnMouseDown((int)MouseButton::Left); SetCapture(hwnd); return;
    case WM_LBUTTONUP:   m_input.OnMouseUp((int)MouseButton::Left); ReleaseCapture(); return;
    case WM_RBUTTONDOWN: m_input.OnMouseDown((int)MouseButton::Right); return;
    case WM_RBUTTONUP:   m_input.OnMouseUp((int)MouseButton::Right); return;
    case WM_MBUTTONDOWN: m_input.OnMouseDown((int)MouseButton::Middle); return;
    case WM_MBUTTONUP:   m_input.OnMouseUp((int)MouseButton::Middle); return;
    case WM_XBUTTONDOWN:
        m_input.OnMouseDown(GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? (int)MouseButton::X1 : (int)MouseButton::X2);
        return;
    case WM_XBUTTONUP:
        m_input.OnMouseUp(GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? (int)MouseButton::X1 : (int)MouseButton::X2);
        return;
    case WM_MOUSEMOVE:
        m_input.OnMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return;
    case WM_MOUSEWHEEL:
        m_input.OnMouseWheel((float)GET_WHEEL_DELTA_WPARAM(wParam) / (float)WHEEL_DELTA);
        return;

    // --- Raw input (WM_INPUT) ---
    case WM_INPUT: {
        UINT size = 0;
        GetRawInputData((HRAWINPUT)lParam, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
        if (size > 0 && size <= sizeof(RAWINPUT)) {
            RAWINPUT raw = {};
            if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, &raw, &size,
                                sizeof(RAWINPUTHEADER)) == size &&
                raw.header.dwType == RIM_TYPEMOUSE &&
                (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                m_input.OnRawMouseMove(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
            }
        }
        return; // DefWindowProc still gets WM_INPUT from WndProc for cleanup
    }

    case WM_ACTIVATEAPP:
        m_focused = (wParam == TRUE);
        if (!m_focused) m_input.Reset();
        return;
    case WM_KILLFOCUS:
        m_focused = false;
        m_input.Reset();
        return;

    case WM_ENTERSIZEMOVE:
        // During modal move/size Windows owns the message loop; a timer keeps
        // the game updating/rendering instead of looking frozen.
        m_inModalLoop = true;
        SetTimer(hwnd, kPumpTimerId, kPumpTimerMs, nullptr);
        return;
    case WM_EXITSIZEMOVE:
        m_inModalLoop = false;
        KillTimer(hwnd, kPumpTimerId);
        return;
    case WM_TIMER:
        if (wParam == kPumpTimerId && m_running && m_game && !m_inTick) {
            TickFrame();
        }
        return;

    case WM_SIZE: {
        m_minimized = (wParam == SIZE_MINIMIZED);
        int w = LOWORD(lParam);
        int h = HIWORD(lParam);
        if (w > 0 && h > 0 && m_renderer.IsReady()) {
            m_pendingWidth = w;
            m_pendingHeight = h;
        }
        return;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return;
    }
    default:
        return;
    }
}

// ------------------------------------------------------------
// LatencyContext
// ------------------------------------------------------------
LatencyContext::LatencyContext() {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    m_ticksToMs = kMillisecondsPerSecond / (double)freq.QuadPart;
}

double LatencyContext::NowMs() const {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * m_ticksToMs;
}

void LatencyContext::BeginFrame() {
    ++m_frameId;
    m_frameStart = NowMs();
    for (auto& t : m_markerTime) t = kMarkerUnsetMs;
}

void LatencyContext::SetMarker(LatencyMarker marker) {
    const int index = (int)marker;
    if (index < 0 || index >= MarkerCount) return;
    m_markerTime[index] = NowMs();
}

void LatencyContext::EndFrame() {
    const double now = NowMs();
    auto span = [this](LatencyMarker a, LatencyMarker b) -> float {
        const double ta = m_markerTime[(int)a];
        const double tb = m_markerTime[(int)b];
        return (ta > kMarkerUnsetMs && tb > kMarkerUnsetMs && tb >= ta)
            ? (float)(tb - ta) : 0.0f;
    };

    LatencyStats s;
    s.frameId = m_frameId;
    s.frameMs = (float)(now - m_frameStart);
    // wait = frame start -> input sample.
    const double inputSample = m_markerTime[(int)LatencyMarker::InputSample];
    s.waitMs = (inputSample > kMarkerUnsetMs && inputSample >= m_frameStart)
        ? (float)(inputSample - m_frameStart) : 0.0f;
    s.inputPumpMs = span(LatencyMarker::InputSample, LatencyMarker::SimulationStart);
    s.simulationMs = span(LatencyMarker::SimulationStart, LatencyMarker::SimulationEnd);
    s.renderSubmitMs = span(LatencyMarker::RenderSubmitStart, LatencyMarker::RenderSubmitEnd);
    s.presentMs = span(LatencyMarker::PresentStart, LatencyMarker::PresentEnd);
    s.renderMs = s.renderSubmitMs + s.presentMs; // legacy combined render/present time
    s.inputToPresentMs = span(LatencyMarker::InputSample, LatencyMarker::PresentEnd);

    const float alpha = kAverageSmoothingAlpha;
    if (m_frameId <= kFirstFrameId) {
        s.averageFrameMs = s.frameMs;
        s.averageLatencyMs = s.inputToPresentMs;
    } else {
        s.averageFrameMs = m_stats.averageFrameMs + alpha * (s.frameMs - m_stats.averageFrameMs);
        s.averageLatencyMs = m_stats.averageLatencyMs + alpha * (s.inputToPresentMs - m_stats.averageLatencyMs);
    }
    m_stats = s;
}

void Engine::SetLowLatency(bool enabled) {
    m_latency.SetLowLatency(enabled);
    m_renderer.SetMaximumFrameLatency(enabled ? kLowLatencyFrameLatency : kDefaultFrameLatency);
}

void Engine::OnPresentBegin(void* context) {
    auto* engine = static_cast<Engine*>(context);
    engine->m_latency.SetMarker(LatencyMarker::RenderSubmitEnd);
    engine->m_latency.SetMarker(LatencyMarker::PresentStart);
}

void Engine::OnPresentEnd(void* context) {
    auto* engine = static_cast<Engine*>(context);
    engine->m_latency.SetMarker(LatencyMarker::PresentEnd);
}

void Engine::SetWindowTitle(const std::wstring& title) {
    m_config.windowTitle = title;
    if (m_hwnd) SetWindowTextW(m_hwnd, m_config.windowTitle.c_str());
}

void Engine::RequestResize(int width, int height) {
    if (width <= 0 || height <= 0 || !m_hwnd) return;
    if (m_fullscreen) {
        // In borderless fullscreen the window follows the monitor; ignore manual resize.
        return;
    }
    RECT rc = { 0, 0, width, height };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(m_hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void Engine::SetMaxDeltaTime(float seconds) {
    m_config.maxDeltaTime = seconds > kMinMaxDeltaSeconds ? seconds : kMinMaxDeltaSeconds;
}

void Engine::SetTimeScale(float scale) {
    m_config.timeScale = scale >= 0.0f ? scale : 0.0f;
}

void Engine::SetFixedTimeStep(float seconds) {
    if (seconds <= 0.0f) {
        m_config.fixedTimeStep = 0.0f;
        m_fixedAccumulator = 0.0;
        return;
    }
    m_config.fixedTimeStep = seconds < kMinFixedTimeStepSeconds ? kMinFixedTimeStepSeconds : seconds;
}

void Engine::SetFullscreen(bool enabled) {
    if (m_fullscreen == enabled) return;
    if (!m_hwnd) {
        m_fullscreen = enabled;
        return;
    }

    if (enabled) {
        m_windowedPlacement = { sizeof(WINDOWPLACEMENT) };
        GetWindowPlacement(m_hwnd, &m_windowedPlacement);

        MONITORINFO mi = { sizeof(MONITORINFO) };
        HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
        if (!GetMonitorInfoW(monitor, &mi)) return;

        SetWindowLongPtrW(m_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(m_hwnd, HWND_TOP,
            mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        m_fullscreen = true;
        return;
    }

    SetWindowLongPtrW(m_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
    if (m_windowedPlacement.length == sizeof(WINDOWPLACEMENT)) {
        SetWindowPlacement(m_hwnd, &m_windowedPlacement);
    } else {
        SetWindowPos(m_hwnd, nullptr, 0, 0, m_width, m_height,
            SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    m_fullscreen = false;
}

void Engine::ApplyPendingResize() {
    if (m_pendingWidth <= 0 || m_pendingHeight <= 0 ||
        !m_renderer.OnResize(m_pendingWidth, m_pendingHeight)) {
        return;
    }

    m_width = m_pendingWidth;
    m_height = m_pendingHeight;
    m_pendingWidth = 0;
    m_pendingHeight = 0;
    if (m_input.IsRelativeMouse()) m_input.EnableRelativeMouse(m_hwnd, true);
    if (m_game) m_game->OnResize(m_width, m_height);
}

void Engine::ShutdownSubsystems() {
    // Drain assets first: it may own audio sounds and needs live workers/renderer.
    if (m_assets) m_assets->Shutdown();
    m_assets.reset();
    if (m_audio) m_audio->Shutdown();
    m_audio.reset();
    m_jobs.reset();
}

bool Engine::PumpMessages() {
    if (m_inModalLoop) return m_running && m_game != nullptr;

    MSG msg = {};
    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            Stop();
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return m_running && m_game != nullptr;
}

float Engine::ClampFrameDelta(float rawDt) const {
    if (rawDt < kMinDeltaSeconds) rawDt = kMinDeltaSeconds;
    const float maxDt = (m_config.maxDeltaTime > kMinMaxDeltaSeconds) ? m_config.maxDeltaTime : kDefaultMaxDeltaSeconds;
    if (rawDt > maxDt) rawDt = maxDt;
    return rawDt;
}

void Engine::UpdateSimulation(float scaledDt) {
    m_latency.SetMarker(LatencyMarker::SimulationStart);
    const float fixedStep = m_config.fixedTimeStep;
    if (fixedStep > 0.0f) {
        const float step = (fixedStep < kMinFixedTimeStepSeconds) ? kMinFixedTimeStepSeconds : fixedStep;
        const double stepD = static_cast<double>(step);
        if (scaledDt > 0.0f) {
            m_fixedAccumulator += static_cast<double>(scaledDt);
        }

        int steps = 0;
        while (m_fixedAccumulator + kFixedStepEpsilon >= stepD && steps < kMaxFixedStepsPerFrame && m_running && m_game) {
            m_deltaTime = step;
            m_totalTime += stepD;
            m_game->Update(step, m_input);
            m_fixedAccumulator -= stepD;
            ++steps;
            if (m_game && m_game->WantsQuit()) Stop();
            if (!m_running || !m_game) break;
        }

        if (steps == 0) {
            m_deltaTime = 0.0f; // no simulation step consumed (e.g. timeScale == 0)
        } else if (steps >= kMaxFixedStepsPerFrame && m_fixedAccumulator > stepD) {
            m_fixedAccumulator = 0.0; // avoid spiral of death after stalls
        }
    } else {
        m_deltaTime = scaledDt;
        m_totalTime += static_cast<double>(scaledDt);
        m_game->Update(m_deltaTime, m_input);
        if (m_game && m_game->WantsQuit()) Stop();
    }
    m_latency.SetMarker(LatencyMarker::SimulationEnd);
}

void Engine::TickFrame() {
    if (!m_running || !m_game || m_inTick) return;
    m_inTick = true;

    m_frameArena.Reset();
    m_latency.BeginFrame();
    const bool paused = IsPaused();
    // Always pace on the waitable swap chain when available. This prevents the
    // CPU from queueing ahead and reduces Present jitter/stutter in windowed mode.
    if (!m_inModalLoop && !paused) m_renderer.WaitForFrameLatency();
    m_latency.SetMarker(LatencyMarker::InputSample);

    // Snapshot previous input state before dispatching this frame's messages.
    m_input.BeginFrame();

    if (!PumpMessages()) {
        m_inTick = false;
        return;
    }

    ApplyPendingResize();

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = static_cast<float>(now.QuadPart - m_lastTick.QuadPart) /
               static_cast<float>(m_freq.QuadPart);
    m_lastTick = now;
    if (dt < kMinDeltaSeconds) dt = kMinDeltaSeconds;
    m_unscaledDeltaTime = dt;

    if (paused) {
        m_deltaTime = 0.0f;
        m_fixedAccumulator = 0.0;
        // Avoid busy-looping while hidden/unfocused. In modal loops the timer
        // drives TickFrame, so blocking here would freeze message processing.
        if (!m_inModalLoop) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, kPausedSleepMs, QS_ALLINPUT);
        }
        m_latency.EndFrame();
        m_inTick = false;
        return;
    }

    // FPS is based on real frame time.
    m_fpsAccum += dt;
    ++m_fpsFrames;
    if (m_fpsAccum >= kFpsUpdateInterval) {
        m_fps = m_fpsFrames > 0 ? static_cast<float>(m_fpsFrames) / m_fpsAccum : 0.0f;
        m_fpsAccum = 0.0f;
        m_fpsFrames = 0;
    }
    ++m_frameCount;

    dt = ClampFrameDelta(dt);
    const float timeScale = (m_config.timeScale >= 0.0f) ? m_config.timeScale : 0.0f;
    const float scaledDt = dt * timeScale;

    m_input.Tick(scaledDt);
    // Commit finished asset decodes before the game reads them this frame.
    if (m_assets) m_assets->Poll();

    UpdateSimulation(scaledDt);

    if (!m_running) {
        m_inTick = false;
        return;
    }

    m_latency.SetMarker(LatencyMarker::RenderSubmitStart);
    m_game->Render(m_renderer);
    m_latency.EndFrame();
    m_inTick = false;
}

int Engine::Run(IGame& game) {
    m_game = &game;
    g_activeEngine = this;
    m_running = true;
    m_deltaTime = 0.0f;
    m_unscaledDeltaTime = 0.0f;
    m_totalTime = 0.0;
    m_fixedAccumulator = 0.0;
    m_frameCount = 0;
    m_fps = 0.0f;
    m_fpsAccum = 0.0f;
    m_fpsFrames = 0;

    if (!CreateWindowAndDevice()) {
        ShutdownSubsystems();
        ShutdownWindowAndDevice();
        g_activeEngine = nullptr;
        m_game = nullptr;
        return kRunFailure;
    }

    if (m_fullscreen) {
        // Apply fullscreen requested before Run()/window creation.
        m_fullscreen = false;
        SetFullscreen(true);
    }

    m_renderer.SetPresentCallbacks(&Engine::OnPresentBegin, &Engine::OnPresentEnd, this);

    game.Initialize(*this);

    QueryPerformanceFrequency(&m_freq);
    QueryPerformanceCounter(&m_lastTick);

    while (m_running) {
        TickFrame();
        if (!m_running) break;
    }

    if (m_hwnd) KillTimer(m_hwnd, kPumpTimerId);
    m_input.EnableRelativeMouse(m_hwnd, false);
    m_input.StopAllVibration();
    ShutdownSubsystems();
    ShutdownWindowAndDevice();
    g_activeEngine = nullptr;
    m_game = nullptr;
    return kRunSuccess;
}

} // namespace lightfeather
