// Minimal 3D scene using the LightFeather Engine public API:
//   - AssetManager with in-memory LFRG texture and LFMH mesh payloads
//   - Renderer 3D pass + 2D textured overlay
//   - DebugOverlay (lightfeather-ui) with live telemetry
// Run with --smoke to exit automatically after a short scripted run (used by CTest).
#include "lightfeather_engine.h"
#include "lightfeather_debug_overlay.h"
#include "lightfeather_gameplay.h"
#include "lightfeather_scene.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

using namespace lightfeather;

namespace {

std::vector<uint8_t> MakeCheckerRgba(int size, int cell) {
    std::vector<uint8_t> rgba(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 255u);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const bool light = (((x / cell) ^ (y / cell)) & 1) == 0;
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4u;
            rgba[i + 0] = light ? 235 : 45;
            rgba[i + 1] = light ? 205 : 130;
            rgba[i + 2] = light ? 95 : 215;
        }
    }
    return rgba;
}

std::vector<Vertex3D> MakeCubeVertices() {
    struct FaceVertex { float px, py, pz, nx, ny, nz, r, g, b, u, v; };
    const FaceVertex faces[] = {
        // +Z
        { -0.5f, -0.5f,  0.5f,  0, 0,  1, 1.0f, 0.35f, 0.35f, 0, 0 },
        {  0.5f, -0.5f,  0.5f,  0, 0,  1, 1.0f, 0.35f, 0.35f, 1, 0 },
        {  0.5f,  0.5f,  0.5f,  0, 0,  1, 1.0f, 0.35f, 0.35f, 1, 1 },
        { -0.5f,  0.5f,  0.5f,  0, 0,  1, 1.0f, 0.35f, 0.35f, 0, 1 },
        // -Z
        {  0.5f, -0.5f, -0.5f,  0, 0, -1, 0.35f, 1.0f, 0.35f, 0, 0 },
        { -0.5f, -0.5f, -0.5f,  0, 0, -1, 0.35f, 1.0f, 0.35f, 1, 0 },
        { -0.5f,  0.5f, -0.5f,  0, 0, -1, 0.35f, 1.0f, 0.35f, 1, 1 },
        {  0.5f,  0.5f, -0.5f,  0, 0, -1, 0.35f, 1.0f, 0.35f, 0, 1 },
        // -X
        { -0.5f, -0.5f, -0.5f, -1, 0, 0, 0.35f, 0.35f, 1.0f, 0, 0 },
        { -0.5f, -0.5f,  0.5f, -1, 0, 0, 0.35f, 0.35f, 1.0f, 1, 0 },
        { -0.5f,  0.5f,  0.5f, -1, 0, 0, 0.35f, 0.35f, 1.0f, 1, 1 },
        { -0.5f,  0.5f, -0.5f, -1, 0, 0, 0.35f, 0.35f, 1.0f, 0, 1 },
        // +X
        {  0.5f, -0.5f,  0.5f,  1, 0, 0, 1.0f, 1.0f, 0.35f, 0, 0 },
        {  0.5f, -0.5f, -0.5f,  1, 0, 0, 1.0f, 1.0f, 0.35f, 1, 0 },
        {  0.5f,  0.5f, -0.5f,  1, 0, 0, 1.0f, 1.0f, 0.35f, 1, 1 },
        {  0.5f,  0.5f,  0.5f,  1, 0, 0, 1.0f, 1.0f, 0.35f, 0, 1 },
        // +Y
        { -0.5f,  0.5f,  0.5f,  0, 1, 0, 1.0f, 0.35f, 1.0f, 0, 0 },
        {  0.5f,  0.5f,  0.5f,  0, 1, 0, 1.0f, 0.35f, 1.0f, 1, 0 },
        {  0.5f,  0.5f, -0.5f,  0, 1, 0, 1.0f, 0.35f, 1.0f, 1, 1 },
        { -0.5f,  0.5f, -0.5f,  0, 1, 0, 1.0f, 0.35f, 1.0f, 0, 1 },
        // -Y
        { -0.5f, -0.5f, -0.5f,  0,-1, 0, 0.35f, 1.0f, 1.0f, 0, 0 },
        {  0.5f, -0.5f, -0.5f,  0,-1, 0, 0.35f, 1.0f, 1.0f, 1, 0 },
        {  0.5f, -0.5f,  0.5f,  0,-1, 0, 0.35f, 1.0f, 1.0f, 1, 1 },
        { -0.5f, -0.5f,  0.5f,  0,-1, 0, 0.35f, 1.0f, 1.0f, 0, 1 },
    };
    std::vector<Vertex3D> out;
    out.reserve(24);
    for (const auto& v : faces) {
        out.push_back(Vertex3D{ v.px, v.py, v.pz, v.nx, v.ny, v.nz,
                                v.r, v.g, v.b, 1.0f, v.u, v.v });
    }
    return out;
}

struct Motion {
    float spinSpeed = 0.0f;
};

class Minimal3DScene final : public IGame {
public:
    explicit Minimal3DScene(bool smoke)
        : m_smoke(smoke), m_navGrid(9, 9, 1.0f, Vec3{ -4.0f, 0.4f, -4.0f }), m_nav(&m_navGrid) {}

    void Initialize(Engine& engine) override {
        m_window = engine.Window();
        m_assets = &engine.Assets(); // lazily creates JobSystem + AssetManager

        const std::vector<uint8_t> rgba = MakeCheckerRgba(64, 8);
        const std::vector<uint8_t> textureBytes = AssetManager::EncodeTextureRGBA(64, 64, rgba.data());
        m_texture = m_assets->LoadMemory(AssetType::Texture, "scene/checker", textureBytes);

        const std::vector<Vertex3D> vertices = MakeCubeVertices();
        const uint32_t indices[] = {
             0, 1, 2,  0, 2, 3,   4, 5, 6,  4, 6, 7,
             8, 9,10,  8,10,11,  12,13,14, 12,14,15,
            16,17,18, 16,18,19,  20,21,22, 20,22,23
        };
        const std::vector<uint8_t> meshBytes = AssetManager::EncodeMesh(
            vertices.data(), static_cast<int>(vertices.size()), indices, 36);
        m_mesh = m_assets->LoadMemory(AssetType::Mesh, "scene/cube", meshBytes);

        // Gameplay foundation: entities, transforms, components and systems.
        MaterialParams shiny;
        shiny.specular = 0.45f;
        shiny.shininess = 48.0f;
        shiny.reflectivity = 0.2f;
        shiny.roughness = 0.3f;

        m_ground = m_world.Create();
        TransformComponent groundTransform;
        groundTransform.position = Vec3{ 0.0f, -1.2f, 0.0f };
        groundTransform.scale = Vec3{ 4.0f, 0.1f, 4.0f };
        m_world.SetTransform(m_ground, groundTransform);
        m_world.Add<MeshRenderable>(m_ground,
            MeshRenderable{ m_mesh, m_texture, Color{ 0.55f, 0.65f, 0.78f, 1.0f } });

        m_center = m_world.Create();
        m_world.Add<Motion>(m_center, Motion{ 1.2f });
        m_world.Add<MeshRenderable>(m_center,
            MeshRenderable{ m_mesh, m_texture, Color{ 1.0f, 1.0f, 1.0f, 1.0f }, shiny });

        // Satellite follows a looping A* route around a blocked grid column.
        for (int y = 3; y <= 5; ++y) m_navGrid.SetWalkable(4, y, false);
        m_satellite = m_world.Create();
        TransformComponent satelliteTransform;
        satelliteTransform.position = m_navGrid.CellToWorld(GridPos{ 1, 1 });
        satelliteTransform.scale = Vec3{ 0.35f, 0.35f, 0.35f };
        m_world.SetTransform(m_satellite, satelliteTransform);
        m_world.Add<AABBCollider>(m_satellite,
            AABBCollider{ Vec3{}, Vec3{ 0.6f, 0.6f, 0.6f } });
        NavigationAgent* agent = m_world.Add<NavigationAgent>(m_satellite);
        agent->speed = 2.0f;
        agent->loop = true;
        m_nav.Plan(m_world, m_satellite, GridPos{ 7, 7 });
        m_world.Add<MeshRenderable>(m_satellite,
            MeshRenderable{ m_mesh, m_texture, Color{ 1.0f, 0.8f, 0.4f, 1.0f }, shiny });

        m_world.AddSystem("navigation", [this](World& world, float dt) {
            m_nav.Update(world, dt);
        });
        m_world.AddSystem("physics", [this](World& world, float dt) {
            m_physics.Step(world, dt);
        });
        m_world.AddSystem("motion", [this](World& world, float) {
            world.Pool<Motion>().ForEach([this, &world](EntityId id, Motion& motion) {
                TransformComponent* t = world.GetTransform(id);
                if (t) t->rotation = Vec3{ m_time * 0.6f, m_time * motion.spinSpeed, 0.0f };
            });
        });

        // Camera looking at the origin; WASD/QE + mouse look after left click.
        m_camera.position = Vec3{ 4.6f, 2.2f, 0.0f };
        m_camera.yaw = -1.5707963f;
        m_camera.pitch = -0.445f;

        m_overlay = std::make_unique<DebugOverlay>(engine);
        m_overlay->SetCustomLines({ "Minimal 3D scene | LMB: mouse look | WASD/QE: move | Esc: quit | F3: HUD" });
    }

    void OnResize(int, int) override {}

    void Update(float dt, Input& input) override {
        m_time += dt;
        ++m_frames;
        if (input.MousePressed(0)) {
            input.EnableRelativeMouse(m_window, !input.IsRelativeMouse());
        }
        m_cameraController.Update(m_camera, dt, input);
        m_world.RunSystems(dt);
        m_overlay->Update(input);
        if (input.WasPressed(VK_ESCAPE)) {
            if (input.IsRelativeMouse()) input.EnableRelativeMouse(m_window, false);
            else m_quit = true;
        }
        if (m_smoke && (m_frames >= 90 || m_time >= 1.5f)) m_quit = true;
    }

    void Render(Renderer& renderer) override {
        if (!m_assets->IsReady(m_texture) || !m_assets->IsReady(m_mesh)) return;

        Render3DParams scene;
        scene.cameraPos = m_camera.position;
        scene.view = m_camera.View();
        const float aspect = (renderer.Height() > 0)
            ? static_cast<float>(renderer.Width()) / static_cast<float>(renderer.Height())
            : 1.0f;
        scene.projection = m_camera.Projection(aspect);
        scene.lightDir = Normalize(Vec3{ 0.4f, 1.0f, -0.3f });
        scene.fogAmount = 0.15f;
        scene.pointLightCount = 1;
        scene.pointLights[0].position = Vec3{ 2.0f, 2.5f, -2.0f };
        scene.pointLights[0].color = Color{ 1.0f, 0.85f, 0.65f, 1.0f };
        scene.pointLights[0].intensity = 2.5f;
        scene.pointLights[0].range = 12.0f;

        renderer.Begin3D(scene);
        DrawWorld3D(m_world, *m_assets, renderer);
        renderer.End3D();

        // 2D quad showing the decoded LFRG texture from AssetManager.
        renderer.DrawTexturedRect(12.0f, static_cast<float>(renderer.Height()) - 92.0f,
                                  80.0f, 80.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                  Color{ 1.0f, 1.0f, 1.0f, 1.0f }, m_assets->GetTexture(m_texture));

        m_overlay->Render();
        m_drawn = true;
    }

    bool WantsQuit() const override { return m_quit; }
    bool Drawn() const { return m_drawn; }
    int Frames() const { return m_frames; }

private:
    bool m_smoke = false;
    HWND m_window = nullptr;
    AssetManager* m_assets = nullptr;
    SceneCamera m_camera;
    CameraController m_cameraController;
    NavigationGrid m_navGrid;
    NavigationSystem m_nav;
    PhysicsSystem m_physics;
    World m_world;
    EntityId m_ground;
    EntityId m_center;
    EntityId m_satellite;
    std::unique_ptr<DebugOverlay> m_overlay;
    AssetId m_texture = AssetManager::InvalidAsset;
    AssetId m_mesh = AssetManager::InvalidAsset;
    float m_time = 0.0f;
    int m_frames = 0;
    bool m_drawn = false;
    bool m_quit = false;
};

} // namespace

int main(int argc, char** argv) {
    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--smoke") == 0) smoke = true;
    }

    EngineConfig cfg;
    cfg.windowTitle = L"LightFeather - Minimal 3D Scene";
    cfg.windowClass = L"LightFeatherMinimal3DWindow";
    cfg.width = smoke ? 640 : 960;
    cfg.height = smoke ? 360 : 540;

    Engine engine(cfg);
    Minimal3DScene scene(smoke);
    if (engine.Run(scene) != 0) return 1;
    if (!scene.Drawn()) return 2;
    if (smoke && scene.Frames() < 2) return 3;
    return 0;
}
