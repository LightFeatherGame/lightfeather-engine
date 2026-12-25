#include "lightfeather_memory.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

using namespace lightfeather;

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++g_failures;
    }
}

bool IsAligned(const void* p, size_t alignment) {
    return (reinterpret_cast<uintptr_t>(p) & (alignment - 1)) == 0;
}

void TestVirtualArenaBasics() {
    constexpr size_t reserveBytes = 4u * 1024u * 1024u;
    constexpr size_t initialCommit = 64u * 1024u;
    LinearArena arena(reserveBytes, initialCommit);
    Check(arena.IsValid(), "virtual arena is valid");
    Check(!arena.IsExternal(), "virtual arena owns its address range");
    Check(arena.Capacity() == reserveBytes, "reserved capacity matches request");
    Check(arena.Committed() >= initialCommit, "initial pages are committed");
    Check(arena.Committed() % arena.PageSize() == 0, "committed size is page aligned");
    Check(arena.Used() == 0 && arena.Remaining() == reserveBytes, "new arena is empty");

    void* first = arena.Allocate(24);
    Check(first != nullptr && IsAligned(first, LinearArena::kDefaultAlignment),
          "default allocation is max-align aligned");
    std::memset(first, 0xA5, 24);
    Check(static_cast<uint8_t*>(first)[0] == 0xA5 && static_cast<uint8_t*>(first)[23] == 0xA5,
          "committed memory is readable and writable");

    void* second = arena.Allocate(37, 64);
    Check(second != nullptr && IsAligned(second, 64), "explicit alignment is honored");
    Check(static_cast<uint8_t*>(second) >= static_cast<uint8_t*>(first) + 24,
          "allocations do not overlap");
    Check(arena.Used() >= static_cast<size_t>(static_cast<uint8_t*>(second) -
                                               static_cast<uint8_t*>(first)) + 37,
          "used tracks aligned allocation end");
    Check(arena.PeakUsed() == arena.Used(), "peak matches used on monotonic growth");
    Check(arena.AllocationCount() == 2, "allocation count tracks successful calls");

    const size_t usedBefore = arena.Used();
    const size_t failuresBefore = arena.FailedAllocationCount();
    Check(arena.Allocate(0) == nullptr, "zero-byte allocation is rejected");
    Check(arena.Allocate(8, 3) == nullptr, "non-power-of-two alignment is rejected");
    Check(arena.Allocate(reserveBytes + 1) == nullptr, "oversized allocation is rejected");
    Check(arena.Used() == usedBefore, "failed allocations do not change used bytes");
    Check(arena.FailedAllocationCount() == failuresBefore + 3, "failed calls are counted");
}

void TestOnDemandCommit() {
    constexpr size_t reserveBytes = 8u * 1024u * 1024u;
    LinearArena arena(reserveBytes, 64u * 1024u);
    Check(arena.IsValid(), "demand-commit arena is valid");
    const size_t initial = arena.Committed();

    uint8_t* large = static_cast<uint8_t*>(arena.Allocate(512u * 1024u, 4096));
    Check(large != nullptr && IsAligned(large, 4096), "large aligned allocation succeeds");
    Check(arena.Committed() > initial, "large allocation commits more pages");
    Check(arena.Committed() < reserveBytes, "commit grows lazily instead of reserving all pages");
    Check(arena.Committed() % arena.PageSize() == 0, "grown commit size is page aligned");

    large[0] = 0x11;
    large[512u * 1024u - 1] = 0x7E;
    Check(large[0] == 0x11 && large[512u * 1024u - 1] == 0x7E,
          "first and last bytes across new pages are accessible");

    const size_t remaining = arena.Remaining();
    void* tail = arena.Allocate(remaining, 1);
    Check(tail != nullptr, "allocation can consume the exact remaining capacity");
    Check(arena.Remaining() == 0 && arena.Committed() == reserveBytes,
          "full allocation commits through capacity");
    Check(arena.Allocate(1) == nullptr, "allocation past capacity fails safely");
}

void TestMarkersAndGeneration() {
    LinearArena arena(1024u * 1024u, 64u * 1024u);
    LinearArena other(64u * 1024u, 64u * 1024u);
    Check(arena.IsValid() && other.IsValid(), "marker test arenas are valid");

    const LinearArena::Marker empty = arena.Mark();
    uint8_t* first = static_cast<uint8_t*>(arena.Allocate(300, 64));
    const LinearArena::Marker outer = arena.Mark();
    uint8_t* innerAlloc = static_cast<uint8_t*>(arena.Allocate(500, 128));
    const size_t afterInner = arena.Used();

    Check(arena.Rewind(outer), "rewind to a valid inner marker succeeds");
    Check(arena.Used() == outer.offset, "rewind restores the exact previous offset");
    uint8_t* reused = static_cast<uint8_t*>(arena.Allocate(500, 128));
    Check(reused == innerAlloc, "rewound storage is reused with the same alignment");
    Check(arena.Used() == afterInner, "reallocation reaches the same offset");

    Check(arena.Rewind(empty), "rewind to the initial marker succeeds");
    Check(arena.Used() == 0, "empty rewind resets the offset");
    Check(arena.Allocate(300, 64) == first, "empty arena reuses its first address");
    Check(!arena.Rewind(other.Mark()), "marker from another arena is rejected");
    Check(arena.Used() != 0, "rejected marker does not change the arena");

    const uint64_t generation = arena.Generation();
    arena.Reset();
    Check(arena.Generation() == generation + 1, "Reset advances the marker generation");
    Check(!arena.Rewind(empty), "marker from before Reset is rejected");
    Check(arena.Used() == 0 && arena.AllocationCount() == 0, "Reset clears per-epoch counters");

    {
        ScopedArenaMarker scope(arena);
        Check(arena.Allocate(99) != nullptr, "allocation inside scope appears");
        Check(arena.Used() != 0, "scoped allocation changes used bytes");
    }
    Check(arena.Used() == 0, "ScopedArenaMarker rewinds at scope exit");

    {
        ScopedArenaMarker scope(arena);
        Check(arena.Allocate(99) != nullptr, "dismissed scope allocation succeeds");
        scope.Dismiss();
    }
    Check(arena.Used() != 0, "dismissed marker keeps allocations");
}

void TestExternalBuffer() {
    alignas(256) uint8_t buffer[4096] = {};
    {
        LinearArena arena(buffer, sizeof(buffer));
        Check(arena.IsValid() && arena.IsExternal(), "external buffer arena is valid");
        Check(arena.Capacity() == sizeof(buffer) && arena.Committed() == sizeof(buffer),
              "external capacity stays fully committed");
        void* p = arena.Allocate(113, 256);
        Check(p != nullptr && IsAligned(p, 256), "over-aligned external allocation works");
        Check(static_cast<uint8_t*>(p) >= buffer &&
              static_cast<uint8_t*>(p) + 113 <= buffer + sizeof(buffer),
              "external allocation remains inside caller storage");
        std::memset(p, 0x5A, 113);
        arena.Reset(true);
        Check(arena.IsValid() && arena.Committed() == sizeof(buffer) && arena.Used() == 0,
              "Reset(true) keeps external storage valid and counted");
    }
}

void TestDecommitAndInvalidConfigs() {
    LinearArena arena(2u * 1024u * 1024u, 64u * 1024u);
    Check(arena.Allocate(256u * 1024u) != nullptr, "decommit test allocation succeeds");
    Check(arena.Committed() > 64u * 1024u, "decommit test grew committed memory");
    arena.Reset(true);
    Check(arena.Used() == 0, "decommitting Reset clears used bytes");
    Check(arena.Committed() == 0, "decommitting Reset returns pages to the OS");

    uint8_t* again = static_cast<uint8_t*>(arena.Allocate(8192, 1));
    Check(again != nullptr && arena.Committed() > 0, "next allocation recommits pages");
    again[0] = 3;
    again[8191] = 9;
    Check(again[0] == 3 && again[8191] == 9, "recommitted pages are writable");

    LinearArena emptyReserve(size_t{ 0 }, 64u * 1024u);
    Check(!emptyReserve.IsValid(), "zero reserve produces an invalid arena");
    Check(emptyReserve.Allocate(8) == nullptr, "invalid arena rejects allocations");
    LinearArena nullExternal(nullptr, 4096);
    Check(!nullExternal.IsValid(), "null external buffer produces an invalid arena");

    LinearArena clamped(arena.PageSize(), 64u * 1024u);
    Check(clamped.IsValid() && clamped.Capacity() == clamped.PageSize(),
          "initial commit is clamped to small reservations");
    Check(clamped.Allocate(1) != nullptr, "clamped arena can allocate");
}

void TestTypedAllocation() {
    struct alignas(256) OverAligned {
        uint8_t bytes[13];
    };
    LinearArena arena(4096, 4096);
    OverAligned* values = arena.AllocateArray<OverAligned>(3);
    Check(values != nullptr && IsAligned(values, alignof(OverAligned)),
          "AllocateArray honors over-alignment");
    Check(arena.AllocateArray<OverAligned>(0) == nullptr, "zero-element array is rejected");
    Check(arena.AllocateArray<OverAligned>((std::numeric_limits<size_t>::max)()) == nullptr,
          "overflowing typed array is rejected");
}

} // namespace

int main() {
    TestVirtualArenaBasics();
    TestOnDemandCommit();
    TestMarkersAndGeneration();
    TestExternalBuffer();
    TestDecommitAndInvalidConfigs();
    TestTypedAllocation();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All LightFeather LinearArena checks passed.\n";
    return 0;
}
