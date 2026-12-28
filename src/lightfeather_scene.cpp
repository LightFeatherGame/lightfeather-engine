#include "lightfeather_scene.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace lightfeather {

Mat4 TransformComponent::ToMatrix() const {
    return Translation(position) * RotationY(rotation.y) * RotationX(rotation.x) *
           RotationZ(rotation.z) * Scaling(scale);
}

World::Slot* World::FindSlot(EntityId entity) {
    if (!IsAlive(entity)) return nullptr;
    return &m_slots[entity.index];
}

const World::Slot* World::FindSlot(EntityId entity) const {
    if (!IsAlive(entity)) return nullptr;
    return &m_slots[entity.index];
}

bool World::IsDescendant(EntityId ancestor, EntityId node) const {
    if (!ancestor.IsValid() || !node.IsValid()) return false;
    std::vector<EntityId> stack{ ancestor };
    while (!stack.empty()) {
        const EntityId current = stack.back();
        stack.pop_back();
        const Slot* slot = FindSlot(current);
        if (!slot) continue;
        for (EntityId child : slot->children) {
            if (child == node) return true;
            stack.push_back(child);
        }
    }
    return false;
}

void World::RemoveChildLink(EntityId parent, EntityId child) {
    Slot* slot = FindSlot(parent);
    if (!slot) return;
    auto& children = slot->children;
    const auto it = std::find(children.begin(), children.end(), child);
    if (it != children.end()) {
        *it = children.back();
        children.pop_back();
    }
}

void World::Reserve(size_t entityCount) {
    m_slots.reserve(entityCount);
    m_free.reserve(entityCount);
    Pool<TransformComponent>().Reserve(entityCount);
}

EntityId World::Create(EntityId parent) {
    uint32_t index = 0;
    EntityId id{};
    if (!m_free.empty()) {
        index = m_free.back();
        m_free.pop_back();
        id = m_slots[index].id;
    } else {
        index = static_cast<uint32_t>(m_slots.size());
        m_slots.emplace_back();
        id = EntityId{ index, 1u };
    }
    Slot& slot = m_slots[index];
    slot.id = id;
    slot.alive = true;
    slot.transform = TransformComponent{};
    slot.children.clear();
    if (parent.IsValid()) {
        if (Slot* p = FindSlot(parent)) {
            slot.transform.parent = parent;
            p->children.push_back(id);
        }
    }
    ++m_aliveCount;
    return id;
}

bool World::Destroy(EntityId entity) {
    if (!IsAlive(entity)) return false;
    std::vector<EntityId> stack{ entity };
    bool destroyed = false;
    while (!stack.empty()) {
        const EntityId id = stack.back();
        stack.pop_back();
        Slot* slot = FindSlot(id);
        if (!slot) continue;
        destroyed = true;
        for (EntityId child : slot->children) stack.push_back(child);
        const EntityId parent = slot->transform.parent;
        if (parent.IsValid()) RemoveChildLink(parent, id);
        slot->children.clear();
        slot->transform = TransformComponent{};
        slot->alive = false;
        uint32_t nextGen = slot->id.generation + 1u;
        if (nextGen == 0u) nextGen = 1u;
        slot->id.generation = nextGen;
        for (const auto& pool : m_pools) pool->OnEntityDestroyed(id);
        m_free.push_back(id.index);
        --m_aliveCount;
    }
    return destroyed;
}

bool World::IsAlive(EntityId entity) const {
    return entity.IsValid() && entity.index < m_slots.size() &&
           m_slots[entity.index].alive && m_slots[entity.index].id.generation == entity.generation;
}

bool World::SetParent(EntityId entity, EntityId parent) {
    Slot* slot = FindSlot(entity);
    if (!slot || entity == parent) return false;
    if (parent.IsValid()) {
        if (!IsAlive(parent) || IsDescendant(entity, parent)) return false;
    }
    const EntityId oldParent = slot->transform.parent;
    if (oldParent == parent) return true;
    if (oldParent.IsValid()) RemoveChildLink(oldParent, entity);
    slot->transform.parent = parent;
    if (parent.IsValid()) FindSlot(parent)->children.push_back(entity);
    return true;
}

EntityId World::Parent(EntityId entity) const {
    const Slot* slot = FindSlot(entity);
    return slot ? slot->transform.parent : EntityId{};
}

TransformComponent* World::GetTransform(EntityId entity) {
    Slot* slot = FindSlot(entity);
    return slot ? &slot->transform : nullptr;
}

const TransformComponent* World::GetTransform(EntityId entity) const {
    const Slot* slot = FindSlot(entity);
    return slot ? &slot->transform : nullptr;
}

bool World::SetTransform(EntityId entity, const TransformComponent& transform) {
    Slot* slot = FindSlot(entity);
    if (!slot) return false;
    const EntityId desiredParent = transform.parent;
    slot->transform.position = transform.position;
    slot->transform.rotation = transform.rotation;
    slot->transform.scale = transform.scale;
    return SetParent(entity, desiredParent);
}

Mat4 World::LocalMatrix(EntityId entity) const {
    const Slot* slot = FindSlot(entity);
    return slot ? slot->transform.ToMatrix() : Mat4{};
}

Mat4 World::WorldMatrix(EntityId entity) const {
    Mat4 result = LocalMatrix(entity);
    EntityId current = entity;
    for (int depth = 0; depth < 1024 && current.IsValid(); ++depth) {
        const Slot* slot = FindSlot(current);
        if (!slot || !slot->transform.parent.IsValid()) break;
        const Slot* parent = FindSlot(slot->transform.parent);
        if (!parent) break;
        result = parent->transform.ToMatrix() * result;
        current = slot->transform.parent;
    }
    return result;
}

void World::AddSystem(std::string name, SystemFn update) {
    m_systems.emplace_back(std::move(name), std::move(update));
}

const std::string& World::SystemName(size_t index) const {
    static const std::string kEmpty;
    return index < m_systems.size() ? m_systems[index].first : kEmpty;
}

void World::RunSystems(float dt) {
    const size_t count = m_systems.size();
    for (size_t i = 0; i < count; ++i) {
        if (m_systems[i].second) m_systems[i].second(*this, dt);
    }
}

void World::Clear() {
    m_slots.clear();
    m_free.clear();
    m_aliveCount = 0;
    for (auto& pool : m_pools) pool->Clear();
    m_systems.clear();
}

Vec3 SceneCamera::Forward() const {
    const float cp = std::cos(pitch);
    return Vec3{ std::sin(yaw) * cp, std::sin(pitch), std::cos(yaw) * cp };
}

Mat4 SceneCamera::View() const {
    const Vec3 forward = Forward();
    return LookAtLH(position, position + forward, Vec3{ 0.0f, 1.0f, 0.0f });
}

Mat4 SceneCamera::Projection(float aspect) const {
    return PerspectiveFovLH(Radians(fovDegrees), aspect > 0.0f ? aspect : 1.0f,
                            nearPlane, farPlane);
}

void CameraController::Update(SceneCamera& camera, float dt, Input& input) {
    camera.yaw += static_cast<float>(input.MouseDX()) * mouseSensitivity;
    camera.pitch -= static_cast<float>(input.MouseDY()) * mouseSensitivity;
    constexpr float kMaxPitch = 1.5533f; // ~89 degrees
    camera.pitch = (std::max)(-kMaxPitch, (std::min)(kMaxPitch, camera.pitch));

    const float wheel = input.ConsumeWheel();
    if (wheel != 0.0f) {
        const float factor = std::pow(speedWheelScale, wheel);
        moveSpeed = (std::max)(minSpeed, (std::min)(maxSpeed, moveSpeed * factor));
    }

    const Vec3 forward = camera.Forward();
    const Vec3 right = Normalize(Cross(Vec3{ 0.0f, 1.0f, 0.0f }, forward));
    float forwardAxis = 0.0f;
    float rightAxis = 0.0f;
    float upAxis = 0.0f;
    if (input.IsDown('W')) forwardAxis += 1.0f;
    if (input.IsDown('S')) forwardAxis -= 1.0f;
    if (input.IsDown('D')) rightAxis += 1.0f;
    if (input.IsDown('A')) rightAxis -= 1.0f;
    if (input.IsDown(VK_SPACE) || input.IsDown('E')) upAxis += 1.0f;
    if (input.IsDown(VK_CONTROL) || input.IsDown('Q')) upAxis -= 1.0f;

    Vec3 velocity = forward * forwardAxis + right * rightAxis +
                    Vec3{ 0.0f, upAxis, 0.0f };
    const float lenSq = LengthSq(velocity);
    if (lenSq > 1e-6f) {
        velocity *= moveSpeed * dt / std::sqrt(lenSq);
        camera.position = camera.position + velocity;
    }
}

void DrawWorld3D(const World& world, const AssetManager& assets, Renderer& renderer) {
    world.Pool<MeshRenderable>().ForEach([&](EntityId id, const MeshRenderable& item) {
        if (!item.visible || !assets.IsReady(item.mesh)) return;
        renderer.DrawMesh(assets.GetMesh(item.mesh), world.WorldMatrix(id),
                          item.tint, item.material, assets.GetTexture(item.texture));
    });
}

} // namespace lightfeather
