#pragma once

// Central allocation helpers. When LIGHTFEATHER_USE_MIMALLOC is enabled (default
// when the mimalloc package is available), these route to mimalloc; otherwise
// they fall back to the C/C++ runtime allocator.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>

#if defined(LIGHTFEATHER_USE_MIMALLOC)
#include <mimalloc.h>
#endif

namespace lightfeather {

inline void* Alloc(size_t size) noexcept {
#if defined(LIGHTFEATHER_USE_MIMALLOC)
    return mi_malloc(size);
#else
    return std::malloc(size);
#endif
}

inline void* AllocAligned(size_t size, size_t alignment) noexcept {
    if (alignment < sizeof(void*)) alignment = sizeof(void*);
    // posix_memalign/_aligned_malloc/mimalloc all require power-of-two alignment.
    if ((alignment & (alignment - 1)) != 0) return nullptr;
#if defined(LIGHTFEATHER_USE_MIMALLOC)
    return mi_malloc_aligned(size, alignment);
#else
#if defined(_MSC_VER)
    return _aligned_malloc(size, alignment);
#else
    void* p = nullptr;
    if (posix_memalign(&p, alignment, size) != 0) return nullptr;
    return p;
#endif
#endif
}

inline void* Calloc(size_t count, size_t size) noexcept {
#if defined(LIGHTFEATHER_USE_MIMALLOC)
    return mi_calloc(count, size);
#else
    return std::calloc(count, size);
#endif
}

inline void* Realloc(void* ptr, size_t newSize) noexcept {
#if defined(LIGHTFEATHER_USE_MIMALLOC)
    return mi_realloc(ptr, newSize);
#else
    return std::realloc(ptr, newSize);
#endif
}

inline void Free(void* ptr) noexcept {
#if defined(LIGHTFEATHER_USE_MIMALLOC)
    mi_free(ptr);
#else
    std::free(ptr);
#endif
}

inline void FreeAligned(void* ptr) noexcept {
#if defined(LIGHTFEATHER_USE_MIMALLOC)
    mi_free(ptr);
#else
#if defined(_MSC_VER)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
#endif
}

template <typename T, typename... Args>
T* New(Args&&... args) {
    void* mem = AllocAligned(sizeof(T), alignof(T));
    if (!mem) throw std::bad_alloc();
    return ::new (mem) T(static_cast<Args&&>(args)...);
}

template <typename T, typename... Args>
T* NewNothrow(Args&&... args) noexcept {
    void* mem = AllocAligned(sizeof(T), alignof(T));
    if (!mem) return nullptr;
    try {
        return ::new (mem) T(static_cast<Args&&>(args)...);
    } catch (...) {
        FreeAligned(mem);
        return nullptr;
    }
}

template <typename T>
void Delete(T* ptr) noexcept {
    if (!ptr) return;
    ptr->~T();
    FreeAligned(ptr);
}

// STL-compatible allocator backed by mimalloc (or the runtime fallback).
template <typename T>
struct Allocator {
    using value_type = T;

    Allocator() noexcept = default;
    template <typename U> Allocator(const Allocator<U>&) noexcept {}

    T* allocate(std::size_t n) {
        if (n > static_cast<std::size_t>(-1) / sizeof(T)) throw std::bad_array_new_length();
        const std::size_t bytes = n == 0 ? sizeof(T) : n * sizeof(T);
        void* p = AllocAligned(bytes, alignof(T));
        if (!p) throw std::bad_alloc();
        return static_cast<T*>(p);
    }

    void deallocate(T* p, std::size_t) noexcept {
        FreeAligned(p);
    }

    template <typename U>
    bool operator==(const Allocator<U>&) const noexcept { return true; }
    template <typename U>
    bool operator!=(const Allocator<U>&) const noexcept { return false; }
};

} // namespace lightfeather
