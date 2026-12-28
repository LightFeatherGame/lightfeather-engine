#include "lightfeather_debug_overlay.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace lightfeather {
namespace {

std::string Format(const char* fmt, ...) {
    char buffer[512];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (n < 0) return {};
    if (static_cast<size_t>(n) < sizeof(buffer)) return std::string(buffer, static_cast<size_t>(n));
    std::string out(static_cast<size_t>(n), '\0');
    va_start(args, fmt);
    std::vsnprintf(out.data(), out.size() + 1, fmt, args);
    va_end(args);
    return out;
}

} // namespace

DebugOverlay::DebugOverlay(Engine& engine, uint32_t toggleKey, const ui::Theme& theme)
    : m_engine(&engine),
      m_toggleKey(toggleKey),
      m_canvas(engine.GetRenderer()),
      m_ui(engine.GetInput(), m_canvas, theme) {}

void DebugOverlay::Update(const Input& input) {
    if (m_toggleKey != 0 && input.WasPressed(m_toggleKey)) {
        Toggle();
    }
}

void DebugOverlay::Render() {
    if (!m_visible || !m_engine) return;

    Engine& engine = *m_engine;
    const LatencyStats latency = engine.GetLatency().GetStats();
    const RenderStats& render = engine.GetRenderer().Stats();

    m_ui.SetTime(static_cast<float>(engine.TotalTime()));
    m_ui.BeginFrame();

    std::vector<std::string> lines;
    lines.reserve(10 + m_customLines.size());
    lines.push_back(Format("LightFeather %s  |  %dx%d  |  F3: HUD",
                           engine.Version(), engine.Width(), engine.Height()));
    lines.push_back(Format("FPS %.1f  Frame %.2f ms  Avg %.2f ms  Input->Present %.2f ms",
                           engine.FPS(), engine.UnscaledDeltaTime() * 1000.0f,
                           latency.averageFrameMs, latency.averageLatencyMs));
    lines.push_back(Format("Sim %.2f ms  Submit %.2f ms  Present %.2f ms  Scale %.2f",
                           latency.simulationMs, latency.renderSubmitMs,
                           latency.presentMs, engine.TimeScale()));
    lines.push_back(Format("Frame #%llu  Time %.1f s  VSync %s  LowLatency %s",
                           static_cast<unsigned long long>(engine.FrameCount()),
                           engine.TotalTime(),
                           engine.IsVSync() ? "ON" : "OFF",
                           engine.IsLowLatency() ? "ON" : "OFF"));
    lines.push_back(Format("Renderer: %u draws, %u tris, %u mesh draws",
                           render.drawCalls, render.triangles, render.meshDraws));

    if (const JobSystem* jobs = engine.TryGetJobSystem()) {
        lines.push_back(Format("Jobs: workers=%u pending=%zu",
                               jobs->WorkerCount(), jobs->PendingJobs()));
    }
    if (const AssetManager* assets = engine.TryGetAssets()) {
        const AssetStats stats = assets->Stats();
        lines.push_back(Format("Assets: ready=%zu loading=%zu failed=%zu cache=%.1f MiB req=%llu hits=%llu",
                               stats.ready, stats.loading, stats.failed,
                               static_cast<double>(stats.cacheBytes) / (1024.0 * 1024.0),
                               static_cast<unsigned long long>(stats.requests),
                               static_cast<unsigned long long>(stats.cacheHits)));
    }
    for (const std::string& line : m_customLines) {
        lines.push_back(line);
    }

    const float lineHeight = m_ui.TextHeight() + 3.0f;
    const float padding = 8.0f;
    float panelWidth = 0.0f;
    for (const std::string& line : lines) {
        panelWidth = (std::max)(panelWidth, m_ui.TextWidth(line.c_str()));
    }
    const float maxWidth = static_cast<float>(m_canvas.Width()) - 24.0f;
    const float x = 12.0f;
    const float y = 12.0f;
    const float w = (std::max)(120.0f, (std::min)(panelWidth + padding * 2.0f, maxWidth));
    const float h = static_cast<float>(lines.size()) * lineHeight + padding * 2.0f;

    const ui::Theme& theme = m_ui.GetTheme();
    Color background = theme.panel;
    background.a = 0.78f;
    m_canvas.Rect(x, y, w, h, background);
    m_canvas.Rect(x, y, w, 1.0f, theme.accent);

    for (size_t i = 0; i < lines.size(); ++i) {
        const Color color = (i == 0) ? theme.accent : ((i == 1) ? theme.text : theme.textDim);
        m_ui.DrawText(lines[i].c_str(), x + padding, y + padding + static_cast<float>(i) * lineHeight, color);
    }

    m_ui.EndFrame();
}

} // namespace lightfeather
