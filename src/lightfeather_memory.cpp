#include "lightfeather_memory.h"
#include "lightfeather_alloc.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace lightfeather {
namespace {

size_t SystemPageSize() noexcept {
#if defined(_WIN32)
    SYSTEM_INFO info = {};
    GetSystemInfo(&info);
    return info.dwPageSize != 0 ? static_cast<size_t>(info.dwPageSize) : size_t{ 4096 };
#else
    const long sz = ::sysconf(_SC_PAGESIZE);
    return sz > 0 ? static_cast<size_t>(sz) : size_t{ 4096 };
#endif
}

constexpr bool IsPowerOfTwo(size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

constexpr bool TryRoundUp(size_t value, size_t alignment, size_t& result) noexcept {
    if (!IsPowerOfTwo(alignment) || value > (std::numeric_limits<size_t>::max)() - (alignment - 1)) {
        return false;
    }
    result = (value + alignment - 1) & ~(alignment - 1);
    return true;
}

} // namespace

LinearArena::LinearArena(size_t reserveBytes, size_t initialCommitBytes) noexcept {
    m_pageSize = SystemPageSize();

    size_t reserve = 0;
    if (!TryRoundUp(reserveBytes, m_pageSize, reserve) || reserve == 0) return;

    size_t chunk = 0;
    if (initialCommitBytes == 0) {
        chunk = m_pageSize;
    } else if (!TryRoundUp(initialCommitBytes, m_pageSize, chunk)) {
        return;
    }
    chunk = chunk > reserve ? reserve : chunk;

#if defined(_WIN32)
    void* base = VirtualAlloc(nullptr, reserve, MEM_RESERVE, PAGE_NOACCESS);
    if (!base) return;

    if (!VirtualAlloc(base, chunk, MEM_COMMIT, PAGE_READWRITE)) {
        VirtualFree(base, 0, MEM_RELEASE);
        return;
    }

    m_base = base;
    m_capacity = reserve;
    m_committed = chunk;
    m_commitChunk = chunk;
    m_external = false;
#else
    // Non-Windows: allocate the full reserve via mimalloc/runtime allocator.
    // Reserve/commit semantics are not available; the block is fully committed.
    void* base = AllocAligned(reserve, m_pageSize);
    if (!base) return;
    m_base = base;
    m_capacity = reserve;
    m_committed = reserve;
    m_commitChunk = chunk;
    m_external = false;
#endif
}

LinearArena::LinearArena(void* buffer, size_t size) noexcept {
    m_pageSize = SystemPageSize();
    if (!buffer || size == 0) return;
    m_base = buffer;
    m_capacity = size;
    m_committed = size;
    m_external = true;
}

LinearArena::~LinearArena() {
    if (m_base && !m_external) {
#if defined(_WIN32)
        VirtualFree(m_base, 0, MEM_RELEASE);
#else
        FreeAligned(m_base);
#endif
    }
    m_base = nullptr;
    m_capacity = 0;
    m_committed = 0;
    m_used = 0;
}

void* LinearArena::AllocateSlow(size_t bytes, size_t alignment) noexcept {
    auto fail = [this]() noexcept -> void* {
        ++m_failedAllocationCount;
        return nullptr;
    };

    if (bytes == 0) return fail();
    if (!IsValid() || !IsPowerOfTwo(alignment)) return fail();

    const uintptr_t baseAddress = reinterpret_cast<uintptr_t>(m_base);
    const uintptr_t maxAddress = (std::numeric_limits<uintptr_t>::max)();
    const size_t mask = alignment - 1;
    if (baseAddress > maxAddress - m_used) return fail();

    const uintptr_t current = baseAddress + m_used;
    if (current > maxAddress - mask) return fail();

    const uintptr_t alignedAddress = (current + mask) & ~static_cast<uintptr_t>(mask);
    if (alignedAddress < baseAddress) return fail();

    const size_t offset = static_cast<size_t>(alignedAddress - baseAddress);
    if (offset > m_capacity || bytes > m_capacity - offset) return fail();
    const size_t end = offset + bytes;

    if (end > m_committed) {
        size_t requiredCommit = 0;
        if (!TryRoundUp(end, m_pageSize, requiredCommit)) return fail();

        // Grow in commit chunks while the final chunk is clamped to capacity.
        size_t targetCommit = requiredCommit;
        if (m_commitChunk != 0) {
            const size_t remainder = targetCommit % m_commitChunk;
            if (remainder != 0) {
                const size_t grow = m_commitChunk - remainder;
                targetCommit = (targetCommit <= m_capacity && grow <= m_capacity - targetCommit)
                    ? (targetCommit + grow)
                    : m_capacity;
            }
        }
        targetCommit = targetCommit > m_capacity ? m_capacity : targetCommit;

        const size_t commitBytes = targetCommit - m_committed;
#if defined(_WIN32)
        void* commitAddress = static_cast<unsigned char*>(m_base) + m_committed;
        if (commitBytes != 0 &&
            !VirtualAlloc(commitAddress, commitBytes, MEM_COMMIT, PAGE_READWRITE)) {
            return fail();
        }
#else
        (void)commitBytes;
#endif
        m_committed = targetCommit;
    }

    m_used = end;
    if (m_used > m_peak) m_peak = m_used;
    ++m_allocationCount;
    return reinterpret_cast<void*>(alignedAddress);
}

bool LinearArena::Rewind(Marker marker) noexcept {
    if (!IsValid() || marker.owner != m_base || marker.generation != m_generation ||
        marker.offset > m_used) {
        return false;
    }
    m_used = marker.offset;
    return true;
}

void LinearArena::Reset(bool releaseCommittedPages) noexcept {
    if (releaseCommittedPages && !m_external && m_committed > 0) {
#if defined(_WIN32)
        if (VirtualFree(m_base, m_committed, MEM_DECOMMIT)) {
            m_committed = 0;
        }
#else
        // Non-Windows fallback is a single allocation; keep it committed.
        (void)releaseCommittedPages;
#endif
    }
    m_used = 0;
    m_peak = 0;
    m_allocationCount = 0;
    m_failedAllocationCount = 0;
    ++m_generation;
}

} // namespace lightfeather
