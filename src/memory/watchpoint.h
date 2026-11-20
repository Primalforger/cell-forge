#pragma once

#include "memory_space.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace cellforge::memory {

inline constexpr std::size_t kMaxWatchBytes = 4;

inline bool watchpoint_valid(u32 ea, u32 bytes)
{
    return bytes != 0 && bytes <= kMaxWatchBytes && ea < MemorySpace::kRamSize &&
           static_cast<u64>(ea) + static_cast<u64>(bytes) <= MemorySpace::kRamSize;
}

inline bool capture_watch(const MemorySpace& mem, u32 ea, u32 bytes, std::array<u8, kMaxWatchBytes>& out)
{
    out.fill(0);
    if (!watchpoint_valid(ea, bytes))
    {
        return false;
    }
    std::memcpy(out.data(), mem.cptr(ea), bytes);
    return true;
}

inline bool watchpoint_changed(const MemorySpace& mem, u32 ea, u32 bytes,
                               const std::array<u8, kMaxWatchBytes>& before)
{
    if (!watchpoint_valid(ea, bytes))
    {
        return false;
    }
    return std::memcmp(before.data(), mem.cptr(ea), bytes) != 0;
}

inline u32 watch_word(const std::array<u8, kMaxWatchBytes>& bytes)
{
    return (u32{bytes[0]} << 24) | (u32{bytes[1]} << 16) | (u32{bytes[2]} << 8) | u32{bytes[3]};
}

} // namespace cellforge::memory
