#pragma once

#include "../memory/memory_space.h"

#include <cstdint>

namespace cellforge::device {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;

// Cell error codes, from RPCS3 `Emu/Cell/ErrorCodes.h`. Held here rather than
// taken from `../kernel/kernel.h` so the device layer does not depend on the
// kernel layer; `tests/device/guest_memory_tests.cpp` asserts the two agree.
inline constexpr u32 kCellOk = 0x00000000;
inline constexpr u32 kCellEfault = 0x8001000d;

// Big-endian access to guest memory.
//
// Every multi-byte field of a guest struct is stored XDR (big-endian): RPCS3
// models each one as `be_t<T>` (see `CellPadData`/`CellPadInfo2` in
// `Emu/Io/pad_types.h` and `Emu/Cell/Modules/cellPad.h`). Reading these through
// plain memcpy would silently byte-swap every value on a little-endian host.
//
// Each accessor returns false when the window is not fully inside main RAM.
// Callers turn that into `kCellEfault` rather than writing through the null
// pointer `MemorySpace::ptr` hands back.

inline bool guest_read(const memory::MemorySpace& mem, u32 ea, u32 size, void* out)
{
	if (!mem.valid(ea, size))
	{
		return false;
	}
	const u8* src = mem.cptr(ea);
	if (src == nullptr)
	{
		return false;
	}
	for (u32 i = 0; i < size; ++i)
	{
		static_cast<u8*>(out)[i] = src[i];
	}
	return true;
}

inline bool guest_write(memory::MemorySpace& mem, u32 ea, u32 size, const void* in)
{
	if (!mem.valid(ea, size))
	{
		return false;
	}
	u8* dst = mem.ptr(ea);
	if (dst == nullptr)
	{
		return false;
	}
	const u8* src = static_cast<const u8*>(in);
	for (u32 i = 0; i < size; ++i)
	{
		dst[i] = src[i];
	}
	return true;
}

inline bool guest_read_be16(const memory::MemorySpace& mem, u32 ea, u16& out)
{
	u8 b[2];
	if (!guest_read(mem, ea, 2, b))
	{
		return false;
	}
	out = static_cast<u16>((static_cast<u16>(b[0]) << 8) | static_cast<u16>(b[1]));
	return true;
}

inline bool guest_write_be16(memory::MemorySpace& mem, u32 ea, u16 value)
{
	const u8 b[2] = {static_cast<u8>((value >> 8) & 0xffu), static_cast<u8>(value & 0xffu)};
	return guest_write(mem, ea, 2, b);
}

inline bool guest_read_be32(const memory::MemorySpace& mem, u32 ea, u32& out)
{
	u8 b[4];
	if (!guest_read(mem, ea, 4, b))
	{
		return false;
	}
	out = (static_cast<u32>(b[0]) << 24) | (static_cast<u32>(b[1]) << 16) |
	      (static_cast<u32>(b[2]) << 8) | static_cast<u32>(b[3]);
	return true;
}

inline bool guest_write_be32(memory::MemorySpace& mem, u32 ea, u32 value)
{
	const u8 b[4] = {
	    static_cast<u8>((value >> 24) & 0xffu),
	    static_cast<u8>((value >> 16) & 0xffu),
	    static_cast<u8>((value >> 8) & 0xffu),
	    static_cast<u8>(value & 0xffu),
	};
	return guest_write(mem, ea, 4, b);
}

inline bool guest_read_be64(const memory::MemorySpace& mem, u32 ea, u64& out)
{
	u8 b[8];
	if (!guest_read(mem, ea, 8, b))
	{
		return false;
	}
	out = 0;
	for (u8 byte : b)
	{
		out = (out << 8) | byte;
	}
	return true;
}

inline bool guest_write_be64(memory::MemorySpace& mem, u32 ea, u64 value)
{
	u8 b[8];
	for (u32 i = 0; i < 8; ++i)
	{
		b[i] = static_cast<u8>((value >> (56 - i * 8)) & 0xffu);
	}
	return guest_write(mem, ea, 8, b);
}

inline bool guest_read_u8(const memory::MemorySpace& mem, u32 ea, u8& out)
{
	return guest_read(mem, ea, 1, &out);
}

inline bool guest_write_u8(memory::MemorySpace& mem, u32 ea, u8 value)
{
	return guest_write(mem, ea, 1, &value);
}

} // namespace cellforge::device