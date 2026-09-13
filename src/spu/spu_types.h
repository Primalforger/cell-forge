#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>

// CellForge SPU subsystem.
//
// The SPU register (and memory) model in this reference implementation stores
// lane 0 as the MOST significant element, which matches the SPU ISA numbering:
// element 0 is the "top" of the register and the instruction stream is stored
// big-endian in the local store (as emitted by the SPU toolchain).

namespace cellforge::spu {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// Sign extend the low `bits` bits of `v` (where bit `bits-1` is the sign).
constexpr s32 sext(s32 v, int bits)
{
	return (v & (1 << (bits - 1))) ? (v - (1 << bits)) : v;
}

// Branch/load-store target arithmetic, identical to RPCS3 (SPUOpcodes.h).
constexpr u32 spu_branch_target(u32 pc, u32 imm = 0)
{
	return (pc + (imm << 2)) & 0x3fffc;
}

constexpr u32 spu_ls_target(u32 pc, u32 imm = 0)
{
	return (pc + (imm << 2)) & 0x3fff0;
}

// 128-bit SPU register. Bytes[0] is the most significant byte (lane 0).
//
// Type names u8/u16/u32/... are fully qualified here because the accessor
// member functions (u16(), u32(), ...) shadow the namespace typedefs inside
// this class scope.
struct VReg
{
	std::array<cellforge::spu::u8, 16> b{};

	constexpr void clear()
	{
		b.fill(0);
	}

	constexpr u8 byte(unsigned i) const
	{
		return b[i];
	}

	constexpr void set_byte(unsigned i, u8 v)
	{
		b[i] = v;
	}

	constexpr cellforge::spu::u16 u16(unsigned i) const // halfword i = bytes[2i, 2i+1]
	{
		return static_cast<cellforge::spu::u16>((cellforge::spu::u16(b[2 * i]) << 8) | b[2 * i + 1]);
	}

	constexpr void set_u16(unsigned i, cellforge::spu::u16 v)
	{
		b[2 * i] = static_cast<cellforge::spu::u8>(v >> 8);
		b[2 * i + 1] = static_cast<cellforge::spu::u8>(v);
	}

	constexpr cellforge::spu::s16 s16(unsigned i) const
	{
		return static_cast<cellforge::spu::s16>(u16(i));
	}

	constexpr void set_s16(unsigned i, cellforge::spu::s16 v)
	{
		set_u16(i, static_cast<cellforge::spu::u16>(v));
	}

	constexpr cellforge::spu::u32 u32(unsigned i) const // word i = bytes[4i, 4i+3]
	{
		return (cellforge::spu::u32(b[4 * i]) << 24) | (cellforge::spu::u32(b[4 * i + 1]) << 16) |
		       (cellforge::spu::u32(b[4 * i + 2]) << 8) | cellforge::spu::u32(b[4 * i + 3]);
	}

	constexpr void set_u32(unsigned i, cellforge::spu::u32 v)
	{
		b[4 * i] = static_cast<cellforge::spu::u8>(v >> 24);
		b[4 * i + 1] = static_cast<cellforge::spu::u8>(v >> 16);
		b[4 * i + 2] = static_cast<cellforge::spu::u8>(v >> 8);
		b[4 * i + 3] = static_cast<cellforge::spu::u8>(v);
	}

	constexpr cellforge::spu::s32 s32(unsigned i) const
	{
		return static_cast<cellforge::spu::s32>(u32(i));
	}

	constexpr void set_s32(unsigned i, cellforge::spu::s32 v)
	{
		set_u32(i, static_cast<cellforge::spu::u32>(v));
	}

	constexpr cellforge::spu::u64 u64(unsigned i) const // doubleword i = bytes[8i, 8i+7]
	{
		return (cellforge::spu::u64(b[8 * i]) << 56) | (cellforge::spu::u64(b[8 * i + 1]) << 48) |
		       (cellforge::spu::u64(b[8 * i + 2]) << 40) | (cellforge::spu::u64(b[8 * i + 3]) << 32) |
		       (cellforge::spu::u64(b[8 * i + 4]) << 24) | (cellforge::spu::u64(b[8 * i + 5]) << 16) |
		       (cellforge::spu::u64(b[8 * i + 6]) << 8) | cellforge::spu::u64(b[8 * i + 7]);
	}

	constexpr void set_u64(unsigned i, cellforge::spu::u64 v)
	{
		for (int k = 0; k < 8; k++)
		{
			b[8 * i + k] = static_cast<cellforge::spu::u8>(v >> (56 - 8 * k));
		}
	}

	constexpr cellforge::spu::s64 s64(unsigned i) const
	{
		return static_cast<cellforge::spu::s64>(u64(i));
	}

	constexpr void set_s64(unsigned i, cellforge::spu::s64 v)
	{
		set_u64(i, static_cast<cellforge::spu::u64>(v));
	}

	// IEEE-754 single-precision interpretation of word i.
	constexpr float f32(unsigned i) const
	{
		return std::bit_cast<float>(u32(i));
	}

	constexpr void set_f32(unsigned i, float v)
	{
		set_u32(i, std::bit_cast<cellforge::spu::u32>(v));
	}

	// IEEE-754 double-precision interpretation of doubleword i.
	constexpr double f64(unsigned i) const
	{
		return std::bit_cast<double>(u64(i));
	}

	constexpr void set_f64(unsigned i, double v)
	{
		set_u64(i, std::bit_cast<cellforge::spu::u64>(v));
	}

	// Replicate a 32-bit value across all four words.
	static constexpr VReg from32r(cellforge::spu::u32 v)
	{
		VReg r;
		for (unsigned i = 0; i < 4; i++)
		{
			r.set_u32(i, v);
		}
		return r;
	}

	// Build from two doublewords; a is the MS 64 bits.
	static constexpr VReg from64(cellforge::spu::u64 a, cellforge::spu::u64 b)
	{
		VReg r;
		r.set_u64(0, a);
		r.set_u64(1, b);
		return r;
	}

	friend constexpr bool operator==(const VReg& a, const VReg& b) = default;
};

// Sequential compiler-style helpers for building VReg values in tests.
struct VRegBuilder
{
	VReg v;

	constexpr VRegBuilder& w0(u32 x)
	{
		v.set_u32(0, x);
		return *this;
	}

	constexpr VRegBuilder& w1(u32 x)
	{
		v.set_u32(1, x);
		return *this;
	}

	constexpr VRegBuilder& w2(u32 x)
	{
		v.set_u32(2, x);
		return *this;
	}

	constexpr VRegBuilder& w3(u32 x)
	{
		v.set_u32(3, x);
		return *this;
	}

	constexpr operator VReg() const
	{
		return v;
	}
};

} // namespace cellforge::spu