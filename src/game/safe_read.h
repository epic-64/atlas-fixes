#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace af {

// Copies `size` bytes from `src` into `dst`, returning false instead of crashing if the
// memory is unreadable. Used for walking game object graphs that may be mid-teardown.
bool SafeCopy(void* dst, const void* src, size_t size);

// Reads a T at `base + offset`. Fails for a null base, a negative offset or bad memory.
// For pointer T, a null result also counts as failure, so chains stop at the first gap.
template <typename T>
bool SafeRead(const void* base, int32_t offset, T& out) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!base || offset < 0) return false;
    if (!SafeCopy(&out, static_cast<const uint8_t*>(base) + offset, sizeof(T))) return false;
    if constexpr (std::is_pointer_v<T>)
        return out != nullptr;
    else
        return true;
}

}  // namespace af
