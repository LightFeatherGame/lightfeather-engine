#pragma once
#include "lightfeather_assets.h"
#include "lightfeather_input.h"
#include "lightfeather_jobs.h"
#include "lightfeather_math.h"
#include "lightfeather_renderer.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

// ------------------------------------------------------------
// LightFeather Engine - gameplay foundation (entity/world)
// Generation-checked entity handles, transform hierarchy, dense typed
// component pools, ordered systems and job-system parallel iteration,
// plus a fly camera and a data-driven 3D render bridge.
// All mutating World APIs are main-thread oriented; ParallelForEach runs
// callbacks concurrently on the given pool, so callbacks must not mutate
// the World structure (only their own component entries).
// ------------------------------------------------------------
namespace lightfeather {

// Index + generation handle. A stale handle never aliases a recycled slot.
struct EntityId {
    uint32_t index = 0;
    uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return generation != 0; }
    constexpr uint64_t Value() const noexcept {
        return (static_cast<uint64_t>(generation) << 32) | index;
    }
    constexpr bool operator==(EntityId other) const noexcept {
        return index == other.index && generation == other.generation;
    }
    constexpr bool operator!=(EntityId other) const noexcept { return !(*this == other); }
};

// Named TransformComponent to avoid hiding the math helper Transform(Mat4, Vec4).
struct TransformComponent {
    Vec3 position{ 0.0f, 0.0f, 0.0f };
    Vec3 rotation{ 0.0f, 0.0f, 0.0f }; // Euler radians, applied as Y * X * Z
    Vec3 scale{ 1.0f, 1.0f, 1.0f };
    EntityId parent{};

    Mat4 ToMatrix() const;
};

class World;

// Dense component storage. Adding or removing entries invalidates pointers
// and references into the pool (swap-with-last removal).
template <typename T>
class ComponentPool {
public:
    bool Add(EntityId entity, const T& value = T{}) {
        return Emplace(entity, value) != nullptr;
    }

    template <typename... Args>
    T* Emplace(EntityId entity, Args&&... args) {
        if (!entity.IsValid()) return nullptr;
        const size_t index = entity.index;
        if (m_sparse.size() <= index) {
            m_sparse.resize(index + 1);
        }
        Slot& slot = m_sparse[index];
        if (slot.dense != 0 && slot.generation == entity.generation) {
            m_dense[slot.dense - 1] = T(std::forward<Args>(args)...);
            return &m_dense[slot.dense - 1];
        }
        const size_t dense = m_dense.size();
        m_dense.emplace_back(std::forward<Args>(args)...);
        m_owners.push_back(entity);
        slot.dense = static_cast<uint32_t>(dense + 1);
        slot.generation = entity.generation;
        return &m_dense[dense];
    }

    bool Remove(EntityId entity) {
        T* ptr = Find(entity);
        if (!ptr) return false;
        const size_t dense = static_cast<size_t>(m_sparse[entity.index].dense - 1u);
        const size_t last = m_dense.size() - 1;
        if (dense != last) {
            m_dense[dense] = std::move(m_dense[last]);
            m_owners[dense] = m_owners[last];
            m_sparse[m_owners[dense].index].dense = static_cast<uint32_t>(dense + 1u);
        }
        m_dense.pop_back();
        m_owners.pop_back();
        m_sparse[entity.index].dense = 0;
        m_sparse[entity.index].generation = 0;
        return true;
    }

    T* Find(EntityId entity) {
        if (!entity.IsValid() || entity.index >= m_sparse.size()) return nullptr;
        const Slot& slot = m_sparse[entity.index];
        if (slot.dense == 0 || slot.generation != entity.generation) return nullptr;
        return &m_dense[slot.dense - 1u];
    }

    const T* Find(EntityId entity) const {
        if (!entity.IsValid() || entity.index >= m_sparse.size()) return nullptr;
        const Slot& slot = m_sparse[entity.index];
        if (slot.dense == 0 || slot.generation != entity.generation) return nullptr;
        return &m_dense[slot.dense - 1u];
    }

    bool Has(EntityId entity) const { return Find(entity) != nullptr; }
    size_t Size() const noexcept { return m_dense.size(); }
    T* Data() noexcept { return m_dense.data(); }
    const T* Data() const noexcept { return m_dense.data(); }
    EntityId Owner(size_t denseIndex) const noexcept {
        return denseIndex < m_owners.size() ? m_owners[denseIndex] : EntityId{};
    }

    void Reserve(size_t capacity) {
        m_dense.reserve(capacity);
        m_owners.reserve(capacity);
        m_sparse.reserve(capacity);
    }

    void Clear() {
        m_dense.clear();
        m_owners.clear();
        m_sparse.clear();
    }

    template <typename Fn>
    void ForEach(Fn&& fn) {
        for (size_t i = 0; i < m_dense.size(); ++i) fn(m_owners[i], m_dense[i]);
    }

    template <typename Fn>
    void ForEach(Fn&& fn) const {
        for (size_t i = 0; i < m_dense.size(); ++i) fn(m_owners[i], m_dense[i]);
    }

private:
    struct Slot {
        uint32_t dense = 0; // 1-based dense index; 0 means absent
        uint32_t generation = 0;
    };

    std::vector<T> m_dense;
    std::vector<EntityId> m_owners;
    std::vector<Slot> m_sparse;
};

class World final {
public:
    World() = default;
    ~World() = default;
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    EntityId Create(EntityId parent = EntityId{});
    // Destroys the entity and its entire subtree, removing their components.
    bool Destroy(EntityId entity);
    bool IsAlive(EntityId entity) const;
    size_t EntityCount() const noexcept { return m_aliveCount; }
    size_t SlotCapacity() const noexcept { return m_slots.size(); }
    // Preallocates entity slots and the transform pool for large scenes.
    void Reserve(size_t entityCount);

    bool SetParent(EntityId entity, EntityId parent);
    EntityId Parent(EntityId entity) const;

    TransformComponent* GetTransform(EntityId entity);
    const TransformComponent* GetTransform(EntityId entity) const;
    bool SetTransform(EntityId entity, const TransformComponent& transform);
    Mat4 LocalMatrix(EntityId entity) const;
    Mat4 WorldMatrix(EntityId entity) const;

    template <typename T>
    ComponentPool<T>& Pool() {
        const std::type_index type(typeid(T));
        auto it = m_poolTypes.find(type);
        if (it == m_poolTypes.end()) {
            const size_t index = m_pools.size();
            m_pools.push_back(std::make_unique<PoolImpl<T>>());
            m_poolTypes.emplace(type, index);
            return static_cast<PoolImpl<T>&>(*m_pools[index]);
        }
        return static_cast<PoolImpl<T>&>(*m_pools[it->second]);
    }

    template <typename T>
    const ComponentPool<T>& Pool() const {
        const std::type_index type(typeid(T));
        auto it = m_poolTypes.find(type);
        if (it == m_poolTypes.end()) {
            static const PoolImpl<T> empty;
            return empty;
        }
        return static_cast<const PoolImpl<T>&>(*m_pools[it->second]);
    }

    template <typename T>
    bool Has(EntityId entity) const { return Pool<T>().Has(entity); }

    template <typename T>
    T* Get(EntityId entity) { return Pool<T>().Find(entity); }

    template <typename T>
    const T* Get(EntityId entity) const { return Pool<T>().Find(entity); }

    template <typename T>
    T* Add(EntityId entity, const T& value = T{}) {
        if (!IsAlive(entity)) return nullptr;
        return Pool<T>().Emplace(entity, value);
    }

    template <typename T, typename... Args>
    T* Emplace(EntityId entity, Args&&... args) {
        if (!IsAlive(entity)) return nullptr;
        return Pool<T>().Emplace(entity, std::forward<Args>(args)...);
    }

    template <typename T>
    bool Remove(EntityId entity) { return Pool<T>().Remove(entity); }

    using SystemFn = std::function<void(World&, float)>;
    void AddSystem(std::string name, SystemFn update);
    size_t SystemCount() const noexcept { return m_systems.size(); }
    const std::string& SystemName(size_t index) const;
    // Runs systems in registration order (snapshot count allows adding systems).
    void RunSystems(float dt);

    // Iterates all entries of one component pool in parallel via JobSystem.
    // grain == 0 uses a chunk size of 1.
    template <typename T, typename Fn>
    void ParallelForEach(JobSystem& jobs, size_t grain, Fn&& fn) {
        ComponentPool<T>& pool = Pool<T>();
        const size_t count = pool.Size();
        if (count == 0) return;
        jobs.ParallelFor(count, grain == 0 ? 1 : grain,
                         [&pool, &fn](size_t i) { fn(pool.Owner(i), pool.Data()[i]); });
    }

    void Clear();

private:
    struct Slot {
        EntityId id;
        TransformComponent transform;
        bool alive = false;
        std::vector<EntityId> children;
    };

    struct IPool {
        virtual ~IPool() = default;
        virtual void OnEntityDestroyed(EntityId entity) = 0;
        virtual void Clear() = 0;
    };

    template <typename T>
    struct PoolImpl final : IPool, ComponentPool<T> {
        void OnEntityDestroyed(EntityId entity) override { this->Remove(entity); }
        void Clear() override { ComponentPool<T>::Clear(); }
    };

    Slot* FindSlot(EntityId entity);
    const Slot* FindSlot(EntityId entity) const;
    bool IsDescendant(EntityId ancestor, EntityId node) const;
    void RemoveChildLink(EntityId parent, EntityId child);

    std::vector<Slot> m_slots;
    std::vector<uint32_t> m_free;
    size_t m_aliveCount = 0;
    std::unordered_map<std::type_index, size_t> m_poolTypes;
    std::vector<std::unique_ptr<IPool>> m_pools;
    std::vector<std::pair<std::string, SystemFn>> m_systems;
};

// Fly/perspective camera driven by WASD + Q/E (or Space/Ctrl), mouse look
// via Input::MouseDX/MouseDY (works with relative/raw mouse) and wheel speed.
struct SceneCamera {
    Vec3 position{ 0.0f, 0.0f, -5.0f };
    float yaw = 0.0f;         // radians, 0 looks toward +Z
    float pitch = 0.0f;       // radians, clamped to +/-89 degrees
    float fovDegrees = 60.0f;
    float nearPlane = 0.1f;
    float farPlane = 100.0f;

    Vec3 Forward() const;
    Mat4 View() const;
    Mat4 Projection(float aspect) const;
};

class CameraController final {
public:
    float mouseSensitivity = 0.0025f;
    float moveSpeed = 4.0f;
    float minSpeed = 0.5f;
    float maxSpeed = 32.0f;
    float speedWheelScale = 1.15f;

    void Update(SceneCamera& camera, float dt, Input& input);
};

// Renderable component: resolved through AssetManager at draw time.
struct MeshRenderable {
    AssetId mesh = AssetManager::InvalidAsset;
    AssetId texture = AssetManager::InvalidAsset;
    Color tint{ 1.0f, 1.0f, 1.0f, 1.0f };
    MaterialParams material;
    bool visible = true;
};

// Draws every visible MeshRenderable with its entity's world transform.
// Call between Renderer::Begin3D() and Renderer::End3D(). Unready assets are skipped.
void DrawWorld3D(const World& world, const AssetManager& assets, Renderer& renderer);

} // namespace lightfeather
