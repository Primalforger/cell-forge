#pragma once

#include <cstdint>

// CellForge PPU subsystem.
//
// 64-bit PowerPC microarchitecture (PPC970FX-style) of the PS3 "Cell" PPE.
// Instructions are 4 bytes, big-endian in memory, and addresses are 32-bit
// effective addresses. The register model and instruction semantics are
// transliterated from RPCS3 (PPUOpcodes.h / PPUInterpreter.cpp / PPUThread.h).

namespace cellforge::ppu {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// Sign extend the low `bits` bits of `v` (where bit `bits-1` is the sign).
constexpr s64 sext64(s64 v, int bits)
{
	return (v & (s64(1) << (bits - 1))) ? (v - (s64(1) << bits)) : v;
}

// Rotate a 64-bit value left by `n` (0..63), mirroring RPCS3's rotl64.
constexpr u64 rotl64(u64 v, u64 n)
{
	n &= 63;
	return n ? ((v << n) | (v >> (64 - n))) : v;
}

constexpr u32 rotl32(u32 v, u32 n)
{
	n &= 31;
	return n ? ((v << n) | (v >> (32 - n))) : v;
}

// 64x64 multiply helpers (used by MULHD/MULLD OV checks and MULHDU).
constexpr u64 mulhu64(u64 a, u64 b)
{
	const u64 a_lo = u32(a);
	const u64 a_hi = a >> 32;
	const u64 b_lo = u32(b);
	const u64 b_hi = b >> 32;
	const u64 lo_lo = a_lo * b_lo;
	const u64 mid_lo = a_hi * b_lo;
	const u64 mid_hi = a_lo * b_hi;
	const u64 hi_hi = a_hi * b_hi;
	const u64 cross = (lo_lo >> 32) + u32(mid_lo) + u32(mid_hi);
	return hi_hi + (mid_lo >> 32) + (mid_hi >> 32) + (cross >> 32);
}

constexpr s64 mulhs64(s64 a, s64 b)
{
	const bool neg = (a < 0) != (b < 0);
	u64 r = mulhu64(a < 0 ? u64(-a) : u64(a), b < 0 ? u64(-b) : u64(b));
	return neg ? -s64(r) : s64(r);
}

// MASK(MA,MB) rotate mask, byte-for-byte from RPCS3 PPUOpcodes.h.
constexpr u64 mft_mask(u64 mb, u64 me)
{
	const u64 mask = ~0ull << (~(me - mb) & 63);
	return (mask >> (mb & 63)) | (mask << ((64 - mb) & 63));
}

} // namespace cellforge::ppu