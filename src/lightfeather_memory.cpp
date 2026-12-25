#include "lightfeather_memory.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace lightfeather {
namespace {

size_t SystemPageSize() noexcept {
    SYSTEM_INFO info = {};
    GetSystemInfo(&info);
    return info.dwPageSize != 0 ? static_cast<size_t>(info.dwPageSize) : size_t{ 4096 };
}

bool IsPowerOfTwo(size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

bool TryRoundUp(size_t value, size_t alignment, size_t& result) noexcept {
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
        VirtualFree(m_base, 0, MEM_RELEASE);
    }
    m_base = nullptr;
    m_capacity = 0;
    m_committed = 0;
    m_used = 0;
}

void* LinearArena::Allocate(size_t bytes, size_t alignment) noexcept {
    if (!IsValid() || bytes == 0 || !IsPowerOfTwo(alignment)) {
        ++m_failedAllocationCount;
        return nullptr;
    }

    const uintptr_t baseAddress = reinterpret_cast<uintptr_t>(m_base);
    const uintptr_t maxAddress = (std::numeric_limits<uintptr_t>::max)();
    const size_t mask = alignment - 1;
    if (baseAddress > maxAddress - m_used) {
        ++m_failedAllocationCount;
        return nullptr;
    }
    const uintptr_t current = baseAddress + m_used;
    if (current > maxAddress - mask) {
        ++m_failedAllocationCount;
        return nullptr;
    }
    const uintptr_t alignedAddress = (current + mask) & ~static_cast<uintptr_t>(mask);
    if (alignedAddress < baseAddress) {
        ++m_failedAllocationCount;
        return nullptr;
    }

    const size_t offset = static_cast<size_t>(alignedAddress - baseAddress);
    if (offset > m_capacity || bytes > m_capacity - offset) {
        ++m_failedAllocationCount;
        return nullptr;
    }
    const size_t end = offset + bytes;

    if (end > m_committed) {
        size_t neededPages = 0;
        if (!TryRoundUp(end, m_pageSize, neededPages)) {
            ++m_failedAllocationCount;
            return nullptr;
        }

        // Grow in commit chunks while the final chunk is clamped to capacity.
        size_t target = neededPages;
        const size_t remainder = target % m_commitChunk;
        if (remainder != 0) {
            const size_t grow = m_commitChunk - remainder;
            target = target <= m_capacity && grow <= m_capacity - target
                ? target + grow : m_capacity;
        }
        target = target > m_capacity ? m_capacity : target;

        void* commitAddress = static_cast<unsigned char*>(m_base) + m_committed;
        const size_t commitBytes = target - m_committed;
        if (commitBytes != 0 &&
            !VirtualAlloc(commitAddress, commitBytes, MEM_COMMIT, PAGE_READWRITE)) {
            ++m_failedAllocationCount;
            return nullptr;
        }
        m_committed = target;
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
        if (VirtualFree(m_base, m_committed, MEM_DECOMMIT)) {
            m_committed = 0;
        }
    }
    m_used = 0;
    m_peak = 0;
    m_allocationCount = 0;
    ++m_generation;
}

} // namespace lightfeather
