#include "lightfeather_engine.h"

#include <cmath>
#include <cstdint>
#include <vector>

using namespace lightfeather;

namespace {

static std::vector<uint8_t> MakeCheckerTexture(int w, int h, int cellSize) {
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const bool light = (((x / cellSize) ^ (y / cellSize)) & 1) == 0;
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[i + 0] = light ? 230 : 40;
            rgba[i + 1] = light ? 200 : 120;
            rgba[i + 2] = light ? 80 : 220;
            rgba[i + 3] = 255;
        }
    }
    return rgba;
}

static std::vector<uint8_t> MakeGradientTexture(int w, int h) {
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[i + 0] = static_cast<uint8_t>((x * 255) / (w > 1 ? (w - 1) : 1));
            rgba[i + 1] = static_cast<uint8_t>((y * 255) / (h > 1 ? (h - 1) : 1));
            rgba[i + 2] = static_cast<uint8_t>(255 - (x * 255) / (w > 1 ? (w - 1) : 1));
            rgba[i + 3] = 255;
        }
    }
    return rgba;
}

class Smoke3DApp final : public IGame {
public:
    void Initialize(Engine& engine) override {
        m_engine = &engine;
        Renderer& r = engine.GetRenderer();

        const std::vector<uint8_t> checker = MakeCheckerTexture(64, 64, 8);
        const std::vector<uint8_t> gradient = MakeGradientTexture(32, 32);
        m_texChecker = r.CreateTexture(checker.data(), 64, 64);
        m_texGradient = r.CreateTexture(gradient.data(), 32, 32);

        struct FaceVertex {
            float px, py, pz;
            float nx, ny, nz;
            float r, g, b, a;
        };

        // Simple colored cube (24 vertices, 36 indices) with per-face normals.
        const FaceVertex verts[] = {
            // front (z+)
            { -0.5f, -0.5f,  0.5f,  0.0f, 0.0f, 1.0f,  1.0f, 0.3f, 0.3f, 1.0f },
            {  0.5f, -0.5f,  0.5f,  0.0f, 0.0f, 1.0f,  1.0f, 0.3f, 0.3f, 1.0f },
            {  0.5f,  0.5f,  0.5f,  0.0f, 0.0f, 1.0f,  1.0f, 0.3f, 0.3f, 1.0f },
            { -0.5f,  0.5f,  0.5f,  0.0f, 0.0f, 1.0f,  1.0f, 0.3f, 0.3f, 1.0f },
            // back (z-)
            {  0.5f, -0.5f, -0.5f,  0.0f, 0.0f, -1.0f, 0.3f, 1.0f, 0.3f, 1.0f },
            { -0.5f, -0.5f, -0.5f,  0.0f, 0.0f, -1.0f, 0.3f, 1.0f, 0.3f, 1.0f },
            { -0.5f,  0.5f, -0.5f,  0.0f, 0.0f, -1.0f, 0.3f, 1.0f, 0.3f, 1.0f },
            {  0.5f,  0.5f, -0.5f,  0.0f, 0.0f, -1.0f, 0.3f, 1.0f, 0.3f, 1.0f },
            // left (x-)
            { -0.5f, -0.5f, -0.5f, -1.0f, 0.0f, 0.0f,  0.3f, 0.3f, 1.0f, 1.0f },
            { -0.5f, -0.5f,  0.5f, -1.0f, 0.0f, 0.0f,  0.3f, 0.3f, 1.0f, 1.0f },
            { -0.5f,  0.5f,  0.5f, -1.0f, 0.0f, 0.0f,  0.3f, 0.3f, 1.0f, 1.0f },
            { -0.5f,  0.5f, -0.5f, -1.0f, 0.0f, 0.0f,  0.3f, 0.3f, 1.0f, 1.0f },
            // right (x+)
            {  0.5f, -0.5f,  0.5f,  1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.3f, 1.0f },
            {  0.5f, -0.5f, -0.5f,  1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.3f, 1.0f },
            {  0.5f,  0.5f, -0.5f,  1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.3f, 1.0f },
            {  0.5f,  0.5f,  0.5f,  1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.3f, 1.0f },
            // top (y+)
            { -0.5f,  0.5f,  0.5f,  0.0f, 1.0f, 0.0f,  1.0f, 0.3f, 1.0f, 1.0f },
            {  0.5f,  0.5f,  0.5f,  0.0f, 1.0f, 0.0f,  1.0f, 0.3f, 1.0f, 1.0f },
            {  0.5f,  0.5f, -0.5f,  0.0f, 1.0f, 0.0f,  1.0f, 0.3f, 1.0f, 1.0f },
            { -0.5f,  0.5f, -0.5f,  0.0f, 1.0f, 0.0f,  1.0f, 0.3f, 1.0f, 1.0f },
            // bottom (y-)
            { -0.5f, -0.5f, -0.5f,  0.0f, -1.0f, 0.0f, 0.3f, 1.0f, 1.0f, 1.0f },
            {  0.5f, -0.5f, -0.5f,  0.0f, -1.0f, 0.0f, 0.3f, 1.0f, 1.0f, 1.0f },
            {  0.5f, -0.5f,  0.5f,  0.0f, -1.0f, 0.0f, 0.3f, 1.0f, 1.0f, 1.0f },
            { -0.5f, -0.5f,  0.5f,  0.0f, -1.0f, 0.0f, 0.3f, 1.0f, 1.0f, 1.0f },
        };

        std::vector<Vertex3D> vertices;
        vertices.reserve(24);
        for (const auto& v : verts) {
            vertices.push_back(Vertex3D{ v.px, v.py, v.pz, v.nx, v.ny, v.nz, v.r, v.g, v.b, v.a });
        }

        const uint32_t indices[] = {
            0, 1, 2, 0, 2, 3,       // front
            4, 5, 6, 4, 6, 7,       // back
            8, 9, 10, 8, 10, 11,    // left
            12, 13, 14, 12, 14, 15, // right
            16, 17, 18, 16, 18, 19, // top
            20, 21, 22, 20, 22, 23  // bottom
        };

        m_cube = r.CreateMesh(vertices.data(), static_cast<int>(vertices.size()), indices, 36);
        m_ready = (m_texChecker != Renderer::InvalidTexture) &&
                  (m_texGradient != Renderer::InvalidTexture) &&
                  (m_cube != Renderer::InvalidMesh);
    }

    void OnResize(int, int) override {}

    void Update(float dt, Input&) override {
        m_time += dt;
        ++m_frames;

        // Animate for a few frames then quit.
        if (m_frames > 120 || m_time > 2.0f) {
            m_quit = true;
        }
    }

    void Render(Renderer& renderer) override {
        if (!m_ready) return;

        // 3D pass: rotating cube.
        Render3DParams scene;
        scene.cameraPos = Vec3{ 0.0f, 1.5f, -4.0f };
        scene.view = LookAtLH(scene.cameraPos, Vec3{ 0.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 1.0f, 0.0f });

        const float aspect = (renderer.Height() > 0)
            ? static_cast<float>(renderer.Width()) / static_cast<float>(renderer.Height())
            : 1.0f;
        scene.projection = PerspectiveFovLH(Radians(60.0f), aspect, 0.1f, 100.0f);
        scene.lightDir = Normalize(Vec3{ 0.4f, 1.0f, -0.2f });
        scene.fogAmount = 0.0f;
        scene.pointLightCount = 1;
        scene.pointLights[0].position = Vec3{ 2.0f, 2.0f, -2.0f };
        scene.pointLights[0].color = Color{ 1.0f, 0.8f, 0.6f, 1.0f };
        scene.pointLights[0].intensity = 2.0f;
        scene.pointLights[0].range = 10.0f;

        renderer.Begin3D(scene);

        const float angle = m_time * 1.5f;
        const Mat4 world = Translation(Vec3{ 0.0f, 0.0f, 0.0f }) * RotationY(angle) * RotationX(angle * 0.7f);

        MaterialParams mat;
        mat.specular = 0.4f;
        mat.shininess = 32.0f;
        mat.reflectivity = 0.25f;
        mat.roughness = 0.3f;
        renderer.DrawMesh(m_cube, world, Color{ 1.0f, 1.0f, 1.0f, 1.0f }, mat);

        // Second mesh instance as a "ground" hint / animation target.
        const Mat4 ground = Translation(Vec3{ 0.0f, -1.2f, 0.0f }) * Scaling(3.0f, 0.1f, 3.0f);
        renderer.DrawMesh(m_cube, ground, Color{ 0.6f, 0.7f, 0.8f, 1.0f });

        renderer.End3D();

        // 2D overlay: textured quad (proves texture path works).
        renderer.DrawTexturedRect(10.0f, 10.0f, 128.0f, 128.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                  Color{ 1.0f, 1.0f, 1.0f, 1.0f }, m_texChecker);
        renderer.DrawTexturedRect(150.0f, 10.0f, 64.0f, 64.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                  Color{ 1.0f, 1.0f, 1.0f, 0.8f }, m_texGradient);

        m_drawn = true;
    }

    bool WantsQuit() const override { return m_quit; }

    bool Ready() const { return m_ready; }
    bool Drawn() const { return m_drawn; }
    int Frames() const { return m_frames; }

private:
    Engine* m_engine = nullptr;
    Renderer::TextureId m_texChecker = Renderer::InvalidTexture;
    Renderer::TextureId m_texGradient = Renderer::InvalidTexture;
    Renderer::MeshId m_cube = Renderer::InvalidMesh;
    float m_time = 0.0f;
    int m_frames = 0;
    bool m_ready = false;
    bool m_drawn = false;
    bool m_quit = false;
};

} // namespace

int main() {
    EngineConfig cfg;
    cfg.windowTitle = L"LightFeather 3D smoke test";
    cfg.windowClass = L"LightFeatherEngine3DSmokeTestWindow";
    cfg.width = 640;
    cfg.height = 360;
    cfg.maxDeltaTime = 0.1f;

    Engine engine(cfg);
    Smoke3DApp app;
    const int rc = engine.Run(app);
    if (rc != 0) return 1;
    if (!app.Ready()) return 2;
    if (!app.Drawn()) return 3;
    if (app.Frames() < 2) return 4;
    return 0;
}
