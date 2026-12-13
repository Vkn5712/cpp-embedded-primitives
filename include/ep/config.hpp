#pragma once
#include <cstddef>

namespace ep {
// 64 bytes on x86-64 and most ARM cores. (std::hardware_destructive_interference_size depends on
// compiler flags, which GCC warns about, so it is fixed here.)
inline constexpr std::size_t kCacheLine = 64;
}  // namespace ep
