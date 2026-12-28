#pragma once
#include "lightfeather_engine.h"
#include "lightfeather_ui.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// ------------------------------------------------------------
// LightFeather Engine - debug HUD built on lightfeather-ui
// Uses RendererCanvas + the DirectWrite font atlas through ui::Ui::DrawText().
// Construct in IGame::Initialize(), call Update() in IGame::Update() and
// Render() at the end of IGame::Render() so the HUD draws over the scene.
// ------------------------------------------------------------
namespace lightfeather {

class DebugOverlay final {
public:
    static constexpr uint32_t kDefaultToggleKey = VK_F3;

    explicit DebugOverlay(Engine& engine, uint32_t toggleKey = kDefaultToggleKey,
                          const ui::Theme& theme = ui::Theme{});
    ~DebugOverlay() = default;

    DebugOverlay(const DebugOverlay&) = delete;
    DebugOverlay& operator=(const DebugOverlay&) = delete;

    bool IsVisible() const { return m_visible; }
    void SetVisible(bool visible) { m_visible = visible; }
    void Toggle() { m_visible = !m_visible; }
    uint32_t ToggleKey() const { return m_toggleKey; }

    // Toggles visibility on ToggleKey press (Win32 virtual key, 0 disables).
    void Update(const Input& input);
    // Draws engine telemetry (FPS, latency, renderer, jobs, assets) and custom lines.
    void Render();

    void SetCustomLines(std::vector<std::string> lines) { m_customLines = std::move(lines); }
    void AddLine(std::string line) { m_customLines.push_back(std::move(line)); }
    void ClearLines() { m_customLines.clear(); }

private:
    Engine* m_engine;
    uint32_t m_toggleKey;
    ui::RendererCanvas m_canvas;
    ui::Ui m_ui;
    bool m_visible = true;
    std::vector<std::string> m_customLines;
};

} // namespace lightfeather
