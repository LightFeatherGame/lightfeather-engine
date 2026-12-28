#include "lightfeather_scene.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace lightfeather;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++g_failures;
    }
}

struct Health {
    float value = 0.0f;
};

struct Velocity {
    Vec3 linear{ 0.0f, 0.0f, 0.0f };
};

void TestEntityLifecycle() {
    World world;
    EntityId invalid{};
    Check(!invalid.IsValid(), "default EntityId is invalid");
    Check(!world.IsAlive(invalid) && !world.Destroy(invalid), "invalid entity is not alive or destroyable");

    const EntityId a = world.Create();
    const EntityId b = world.Create();
    Check(a.IsValid() && b.IsValid() && a != b, "created entities have distinct valid ids");
    Check(world.EntityCount() == 2, "entity count matches creations");
    Check(world.GetTransform(a) != nullptr, "new entity has a transform");
    Check(ApproxEqual(world.WorldMatrix(a), Mat4::Identity()), "new entity has identity world matrix");

    Check(world.Destroy(a), "entity is destroyed");
    Check(!world.IsAlive(a), "destroyed entity is not alive");
    Check(world.GetTransform(a) == nullptr && !world.SetTransform(a, TransformComponent{}),
          "destroyed entity has no transform");
    Check(world.EntityCount() == 1, "entity count decreases on destroy");
    Check(!world.Destroy(a), "double destroy returns false");

    const EntityId c = world.Create();
    Check(c != a && c.index == a.index && c.generation != a.generation,
          "recycled slot gets a new generation");
    Check(!world.IsAlive(a), "stale handle does not alias the recycled entity");
    Check(world.EntityCount() == 2, "recycled entity is alive");
}

void TestHierarchy() {
    World world;
    const EntityId root = world.Create();
    const EntityId child = world.Create(root);
    const EntityId grandchild = world.Create(child);
    const EntityId other = world.Create();

    Check(world.Parent(root) == EntityId{}, "root has no parent");
    Check(world.Parent(child) == root && world.Parent(grandchild) == child, "parent links are stored");

    TransformComponent t;
    t.position = Vec3{ 1.0f, 2.0f, 3.0f };
    Check(world.SetTransform(root, t), "SetTransform succeeds");
    Check(world.GetTransform(root)->position.x == 1.0f, "SetTransform stores position");

    const Mat4 expected = world.LocalMatrix(root) * world.LocalMatrix(child) * world.LocalMatrix(grandchild);
    Check(ApproxEqual(world.WorldMatrix(grandchild), expected),
          "WorldMatrix composes local matrices from root to leaf");

    Check(!world.SetParent(root, grandchild), "reparenting under a descendant is rejected");
    Check(!world.SetParent(root, root), "reparenting under self is rejected");
    Check(!world.SetParent(root, EntityId{ 999, 7 }), "reparenting under invalid entity is rejected");
    Check(world.SetParent(grandchild, other), "valid reparenting succeeds");
    Check(world.Parent(grandchild) == other, "parent link updates on reparenting");

    Check(world.Destroy(root), "root subtree is destroyed");
    Check(!world.IsAlive(root) && !world.IsAlive(child), "children die with their parent");
    Check(world.IsAlive(grandchild) && world.Parent(grandchild) == other,
          "reparented descendant survives and keeps its new parent");
    Check(world.EntityCount() == 2, "only root and child were removed");
}

void TestComponentPools() {
    World world;
    const EntityId a = world.Create();
    const EntityId b = world.Create();
    const EntityId c = world.Create();

    Check(world.Add<Health>(a, Health{ 10.0f }) != nullptr, "component is added");
    Check(world.Add<Health>(b, Health{ 20.0f }) != nullptr, "second component is added");
    Check(world.Add<Health>(a, Health{ 15.0f }) != nullptr, "existing component is replaced");
    Check(world.Get<Health>(a)->value == 15.0f, "replacement updates value");
    Check(world.Get<Health>(b)->value == 20.0f, "other entity is unaffected");
    Check(world.Pool<Health>().Size() == 2, "pool size tracks components");

    Check(world.Emplace<Velocity>(c, Velocity{ Vec3{ 1.0f, 2.0f, 3.0f } }) != nullptr, "Emplace constructs component");
    Check(world.Get<Velocity>(c)->linear.y == 2.0f, "Emplace forwards arguments");
    Check(!world.Has<Health>(c) && world.Has<Velocity>(c), "pools are independent per type");

    Check(world.Remove<Health>(a), "component is removed");
    Check(!world.Has<Health>(a), "removed component is absent");
    Check(world.Get<Health>(b)->value == 20.0f, "swap-with-last removal preserves survivors");
    Check(world.Pool<Health>().Owner(0) == b, "owner index follows swapped component");
    Check(!world.Remove<Health>(a), "double removal returns false");

    ComponentPool<Health>& pool = world.Pool<Health>();
    int visited = 0;
    pool.ForEach([&](EntityId id, Health& h) {
        Check(id == b, "ForEach reports owning entity");
        h.value += 5.0f;
        ++visited;
    });
    Check(visited == 1 && world.Get<Health>(b)->value == 25.0f, "ForEach mutates components");

    const EntityId stale = a;
    Check(pool.Find(stale) == nullptr, "stale entity cannot find a component");
    Check(world.Destroy(b), "entity with component is destroyed");
    Check(world.Pool<Health>().Size() == 0, "destroy removes components from all pools");
    Check(world.Get<Velocity>(c) != nullptr, "other components remain intact");
}

void TestSystemsAndParallelForEach() {
    World world;
    std::vector<std::string> order;
    float receivedDt = 0.0f;

    world.AddSystem("first", [&](World& w, float dt) {
        order.push_back("first");
        receivedDt = dt;
        const EntityId e = w.Create();
        w.Add<Health>(e, Health{ 1.0f });
    });
    world.AddSystem("second", [&](World&, float) {
        order.push_back("second");
    });
    Check(world.SystemCount() == 2, "systems are registered");
    Check(world.SystemName(0) == "first" && world.SystemName(1) == "second", "system names are stored");
    Check(world.SystemName(99).empty(), "out-of-range system name is empty");

    world.RunSystems(0.25f);
    Check(order.size() == 2 && order[0] == "first" && order[1] == "second",
          "systems run in registration order");
    Check(receivedDt == 0.25f, "systems receive the frame delta");
    Check(world.Pool<Health>().Size() == 1, "system-created entity owns its component");

    for (int i = 0; i < 128; ++i) {
        const EntityId e = world.Create();
        world.Add<Health>(e, Health{ static_cast<float>(i) });
    }
    Check(world.Pool<Health>().Size() == 129, "parallel fixture created");

    JobSystem jobs(JobSystemConfig{ 2u, 0u });
    world.ParallelForEach<Health>(jobs, 8u, [](EntityId, Health& h) {
        h.value = h.value * 2.0f + 1.0f;
    });
    int bad = 0;
    world.Pool<Health>().ForEach([&](EntityId id, const Health& h) {
        if (!id.IsValid() || !world.IsAlive(id)) ++bad;
        const float original = (h.value - 1.0f) * 0.5f;
        const float expected = original * 2.0f + 1.0f;
        if (std::fabs(h.value - expected) > 1e-5f) ++bad;
    });
    Check(bad == 0, "ParallelForEach preserves valid owners and updates every component");
    Check(jobs.PendingJobs() == 0, "job queue is drained after ParallelForEach");

    world.Clear();
    Check(world.EntityCount() == 0 && world.SlotCapacity() == 0, "Clear resets entities");
    Check(world.Pool<Health>().Size() == 0 && world.SystemCount() == 0, "Clear resets pools and systems");
}

void TestCameraAndController() {
    SceneCamera camera;
    Check(ApproxEqual(camera.Forward(), Vec3{ 0.0f, 0.0f, 1.0f }), "camera looks toward +Z by default");
    Check(ApproxEqual(camera.View(), LookAtLH(camera.position, camera.position + camera.Forward(),
                                             Vec3{ 0.0f, 1.0f, 0.0f })),
          "SceneCamera::View matches LookAtLH");
    Check(ApproxEqual(camera.Projection(16.0f / 9.0f),
                      PerspectiveFovLH(Radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f)),
          "SceneCamera::Projection matches PerspectiveFovLH");

    CameraController controller;
    Input input;
    input.UseRawMouse(true);
    input.BeginFrame(0.016f);

    input.OnRawMouseMove(40, -20);
    controller.Update(camera, 0.016f, input);
    Check(camera.yaw > 0.0f && camera.pitch > 0.0f, "mouse look updates yaw and pitch");
    Check(input.RawMouseDX() == 40 && input.RawMouseDY() == -20, "raw mouse deltas are preserved");

    input.BeginFrame(0.016f);
    input.OnRawMouseMove(0, -100000);
    controller.Update(camera, 0.016f, input);
    Check(camera.pitch <= 1.5534f, "pitch is clamped below vertical");

    const Vec3 start = camera.position;
    const Vec3 forward = camera.Forward();
    input.BeginFrame(0.016f);
    input.OnKeyDown('W');
    controller.Update(camera, 0.5f, input);
    const Vec3 moved = camera.position - start;
    Check(Length(moved) > 0.0f && Dot(Normalize(moved), forward) > 0.999f,
          "W moves along camera forward");
    input.OnKeyUp('W');

    const float speedBefore = controller.moveSpeed;
    input.BeginFrame(0.016f);
    input.OnMouseWheel(2.0f);
    controller.Update(camera, 0.016f, input);
    Check(controller.moveSpeed > speedBefore && input.ConsumeWheel() == 0.0f,
          "wheel adjusts speed and consumes the delta");

    const MeshRenderable renderable;
    Check(renderable.mesh == AssetManager::InvalidAsset &&
          renderable.texture == AssetManager::InvalidAsset && renderable.visible,
          "MeshRenderable starts with invalid asset ids and is visible");
}

} // namespace

int main() {
    TestEntityLifecycle();
    TestHierarchy();
    TestComponentPools();
    TestSystemsAndParallelForEach();
    TestCameraAndController();
    std::cout << "scene/world: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
