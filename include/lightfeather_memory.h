#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace lightfeather {

// Monotonic bump allocator backed by a reserved VirtualAlloc range on Windows.
// Physical pages are committed on demand and never relocated, so every pointer
// stays valid until Reset()/Rewind(). Allocation is O(1), lock-free and returns
// nullptr instead of throwing. One arena belongs to one thread at a time.
// Rewind()/Reset() do not run destructors; destroy non-trivial objects first.
class LinearArena {
public:
    static constexpr size_t kDefaultReserveBytes = 16u * 1024u * 1024u;
    static constexpr size_t kDefaultInitialCommitBytes = 64u * 1024u;
    static constexpr size_t kDefaultAlignment = alignof(std::max_align_t);

    struct Marker {
        size_t offset = 0;
        const void* owner = nullptr;
        uint64_t generation = 0;
    };

    // Reserves reserveBytes and commits initialCommitBytes (at least one page).
    // Check IsValid() after construction: failures leave a safely unusable arena.
    explicit LinearArena(size_t reserveBytes = kDefaultReserveBytes,
                         size_t initialCommitBytes = kDefaultInitialCommitBytes) noexcept;
    // Wraps caller-owned memory; Reset(true) has no decommit effect in this mode.
    LinearArena(void* buffer, size_t size) noexcept;
    ~LinearArena();

    LinearArena(const LinearArena&) = delete;
    LinearArena& operator=(const LinearArena&) = delete;

    [[nodiscard]] bool IsValid() const noexcept { return m_base != nullptr && m_capacity != 0; }
    [[nodiscard]] bool IsExternal() const noexcept { return m_external; }

    // Returns bytes aligned to alignment, or nullptr on zero size, invalid
    // alignment, capacity exhaustion or a failed page commit. Used is unchanged
    // by a failed allocation.
    [[nodiscard]] void* Allocate(size_t bytes, size_t alignment = kDefaultAlignment) noexcept {
        // Fast path: bump pointer with no extra work when memory is already committed.
        if (bytes != 0 && m_base != nullptr && alignment != 0) {
            const size_t mask = alignment - 1;
            if ((alignment & mask) == 0) { // power-of-two
                const uintptr_t base = reinterpret_cast<uintptr_t>(m_base);
                const uintptr_t maxAddress = (std::numeric_limits<uintptr_t>::max)();
                if (base <= maxAddress - m_used) {
                    const uintptr_t current = base + m_used;
                    if (current <= maxAddress - mask) {
                        const uintptr_t aligned = (current + mask) & ~static_cast<uintptr_t>(mask);
                        if (aligned >= base) {
                            const size_t offset = static_cast<size_t>(aligned - base);
                            const size_t end = offset + bytes;
                            if (end >= offset && end <= m_committed) {
                                m_used = end;
                                if (end > m_peak) m_peak = end;
                                ++m_allocationCount;
                                return reinterpret_cast<void*>(aligned);
                            }
                        }
                    }
                }
            }
        }
        return AllocateSlow(bytes, alignment);
    }

    template <typename T>
    [[nodiscard]] T* AllocateArray(size_t count = 1) noexcept {
        if (count == 0 || count > (std::numeric_limits<size_t>::max)() / sizeof(T)) {
            return nullptr;
        }
        return static_cast<T*>(Allocate(sizeof(T) * count, alignof(T)));
    }

    // Markers are validated by arena identity and a reset generation.
    [[nodiscard]] Marker Mark() const noexcept { return Marker{ m_used, m_base, m_generation }; }
    [[nodiscard]] bool Rewind(Marker marker) noexcept;

    // Resets used/peak/allocation counters (including failed allocations).
    // releaseCommittedPages also decommits the pages back to the OS; the next
    // Allocate commits them again on demand.
    void Reset(bool releaseCommittedPages = false) noexcept;

    size_t Capacity() const noexcept { return m_capacity; }
    size_t Committed() const noexcept { return m_committed; }
    size_t Used() const noexcept { return m_used; }
    size_t Remaining() const noexcept { return m_capacity - m_used; }
    size_t PeakUsed() const noexcept { return m_peak; }
    size_t AllocationCount() const noexcept { return m_allocationCount; }
    size_t FailedAllocationCount() const noexcept { return m_failedAllocationCount; }
    size_t PageSize() const noexcept { return m_pageSize; }
    uint64_t Generation() const noexcept { return m_generation; }

private:
    void* AllocateSlow(size_t bytes, size_t alignment) noexcept;

    void* m_base = nullptr;
    size_t m_capacity = 0;
    size_t m_committed = 0;
    size_t m_used = 0;
    size_t m_peak = 0;
    size_t m_pageSize = 0;
    size_t m_commitChunk = 0;
    size_t m_allocationCount = 0;
    size_t m_failedAllocationCount = 0;
    uint64_t m_generation = 0;
    bool m_external = false;
};

// RAII marker: rewinds on destruction unless Dismiss() is called first.
class ScopedArenaMarker {
public:
    explicit ScopedArenaMarker(LinearArena& arena) noexcept
        : m_arena(arena), m_marker(arena.Mark()) {}
    ~ScopedArenaMarker() {
        if (m_active) (void)m_arena.Rewind(m_marker);
    }

    ScopedArenaMarker(const ScopedArenaMarker&) = delete;
    ScopedArenaMarker& operator=(const ScopedArenaMarker&) = delete;

    void Dismiss() noexcept { m_active = false; }
    [[nodiscard]] LinearArena::Marker Marker() const noexcept { return m_marker; }

private:
    LinearArena& m_arena;
    LinearArena::Marker m_marker;
    bool m_active = true;
};

} // namespace lightfeather
