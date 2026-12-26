#include "lightfeather_engine.h"

#include <cmath>
#include <cstdint>
#include <vector>

using namespace lightfeather;

namespace {

static std::vector<uint8_t> MakeFrame(int w, int h, int frame) {
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            const int d = (x + y + frame * 4) % 64;
            rgba[i + 0] = static_cast<uint8_t>((d * 4) & 255);
            rgba[i + 1] = static_cast<uint8_t>(255 - ((d * 4) & 255));
            rgba[i + 2] = static_cast<uint8_t>((x * 255) / (w > 1 ? (w - 1) : 1));
            rgba[i + 3] = 255;
        }
    }
    return rgba;
}

class TextureAnimApp final : public IGame {
public:
    void Initialize(Engine& engine) override {
        m_engine = &engine;
        Renderer& r = engine.GetRenderer();

        m_pixels = MakeFrame(m_width, m_height, 0);
        m_texture = r.CreateTexture(m_pixels.data(), m_width, m_height);
        m_ready = (m_texture != Renderer::InvalidTexture);
    }

    void OnResize(int, int) override {}

    void Update(float dt, Input&) override {
        m_time += dt;
        m_accum += dt;
        ++m_frames;

        // Update texture at ~20 FPS as a simple CPU-side animation.
        constexpr float kFrameStep = 1.0f / 20.0f;
        while (m_accum >= kFrameStep) {
            m_accum -= kFrameStep;
            ++m_animFrame;
            m_pixels = MakeFrame(m_width, m_height, m_animFrame);
            if (m_engine) {
                m_engine->GetRenderer().UpdateTexture(m_texture, m_pixels.data(), 0, 0, m_width, m_height);
                ++m_textureUpdates;
            }
        }

        if (m_frames > 90 || m_time > 1.5f) {
            m_quit = true;
        }
    }

    void Render(Renderer& renderer) override {
        if (!m_ready) return;

        const float t = m_time;

        // Animated textured sprites.
        for (int i = 0; i < 6; ++i) {
            const float x = 20.0f + static_cast<float>(i) * 70.0f + std::sin(t * 2.0f + static_cast<float>(i) * 0.5f) * 10.0f;
            const float y = 60.0f + std::cos(t * 2.5f + static_cast<float>(i) * 0.3f) * 20.0f;
            const float s = 48.0f + std::sin(t * 3.0f + static_cast<float>(i)) * 6.0f;
            renderer.DrawTexturedRect(x, y, s, s, 0.0f, 0.0f, 1.0f, 1.0f,
                Color{ 1.0f, 1.0f, 1.0f, 1.0f }, m_texture);
        }

        // Animated color-only rects.
        renderer.DrawRect(20.0f, 220.0f, 200.0f + std::sin(t * 4.0f) * 30.0f, 24.0f,
            Color{ 0.2f + 0.2f * std::sin(t), 0.6f, 0.9f, 1.0f });
        renderer.DrawRectCentered(320.0f, 180.0f, 80.0f, 80.0f,
            Color{ 0.9f, 0.4f + 0.3f * std::sin(t * 2.0f), 0.2f, 1.0f });

        m_drawn = true;
    }

    bool WantsQuit() const override { return m_quit; }

    bool Ready() const { return m_ready; }
    bool Drawn() const { return m_drawn; }
    int TextureUpdates() const { return m_textureUpdates; }
    int Frames() const { return m_frames; }

private:
    Engine* m_engine = nullptr;
    Renderer::TextureId m_texture = Renderer::InvalidTexture;
    std::vector<uint8_t> m_pixels;
    int m_width = 32;
    int m_height = 32;
    int m_animFrame = 0;
    int m_textureUpdates = 0;
    int m_frames = 0;
    float m_time = 0.0f;
    float m_accum = 0.0f;
    bool m_ready = false;
    bool m_drawn = false;
    bool m_quit = false;
};

} // namespace

int main() {
    EngineConfig cfg;
    cfg.windowTitle = L"LightFeather texture animation test";
    cfg.windowClass = L"LightFeatherEngineTextureAnimTestWindow";
    cfg.width = 640;
    cfg.height = 360;
    cfg.maxDeltaTime = 0.1f;

    Engine engine(cfg);
    TextureAnimApp app;
    const int rc = engine.Run(app);
    if (rc != 0) return 1;
    if (!app.Ready()) return 2;
    if (!app.Drawn()) return 3;
    if (app.TextureUpdates() < 2) return 4;
    if (app.Frames() < 2) return 5;
    return 0;
}
