#pragma once

#include "spu_types.h"

#include <array>
#include <cstring>

namespace cellforge::spu {

// The SPU local store: 256 KiB of byte-addressable storage. Quadword accesses
// are naturally aligned in the interpreter (addresses masked with 0x3fff0), the
// same masking the hardware performs, so accessor here is bounds-free by
// construction (only `< 0x40000` is possible after masking).

inline constexpr u32 spu_ls_size = 0x40000;    // 256 KiB
inline constexpr u32 spu_ls_quad_mask = 0x3fff0;

struct LocalStore
{
	std::array<u8, spu_ls_size> data{};

	void clear()
	{
		data.fill(0);
	}

	bool empty() const
	{
		for (u8 b : data)
		{
			if (b != 0)
			{
				return false;
			}
		}
		return true;
	}

	u8 read_byte(u32 addr) const
	{
		return data[addr & 0x3ffff];
	}

	void write_byte(u32 addr, u8 value)
	{
		data[addr & 0x3ffff] = value;
	}

	// Big-endian 32-bit word (instruction stream / scalar access).
	u32 read_word(u32 addr) const
	{
		const u32 a = addr & 0x3ffff;
		return (u32(data[a]) << 24) | (u32(data[a + 1]) << 16) | (u32(data[a + 2]) << 8) | u32(data[a + 3]);
	}

	void write_word(u32 addr, u32 value)
	{
		const u32 a = addr & 0x3ffff;
		data[a] = static_cast<u8>(value >> 24);
		data[a + 1] = static_cast<u8>(value >> 16);
		data[a + 2] = static_cast<u8>(value >> 8);
		data[a + 3] = static_cast<u8>(value);
	}

	VReg read_quad(u32 addr) const
	{
		const u32 a = addr & spu_ls_quad_mask;
		VReg r;
		for (unsigned i = 0; i < 16; i++)
		{
			r.set_byte(i, data[a + i]);
		}
		return r;
	}

	void write_quad(u32 addr, const VReg& v)
	{
		const u32 a = addr & spu_ls_quad_mask;
		for (unsigned i = 0; i < 16; i++)
		{
			data[a + i] = v.byte(i);
		}
	}

	void copy_in(u32 addr, const u8* src, u32 count)
	{
		const u32 a = addr & 0x3ffff;
		for (u32 i = 0; i < count; i++)
		{
			data[(a + i) & 0x3ffff] = src[i];
		}
	}

	void copy_out(u32 addr, u8* dst, u32 count) const
	{
		const u32 a = addr & 0x3ffff;
		for (u32 i = 0; i < count; i++)
		{
			dst[i] = data[(a + i) & 0x3ffff];
		}
	}
};

} // namespace cellforge::spu