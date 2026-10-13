#pragma once

#include "rsx_address.h"

#include "../memory/memory_space.h"

#include <cstring>
#include <functional>

namespace cellforge::rsx {

// The RSX library resolves addresses and fetches data through
// `AddressContext::read_bytes` so it never has to know about `MemorySpace`
// (rsx_address.h). This bridge is the other half -- the *supplier* the deferred
// work item calls out -- kept as a header the emulator includes rather than a
// dependency of `cellforge_rsx` itself, so the library stays free of emulator
// internals.
//
// The callback matches the contract `index_span.cpp` relies on: `size` guest
// bytes are copied from `ea` into `out` in guest order (big-endian values arrive
// as the guest wrote them, and the caller byte-swaps), and a range that is not
// fully mapped returns false. A zero-length read trivially succeeds.

inline std::function<bool(u32, u32, void*)> memory_read_bytes(const memory::MemorySpace& mem)
{
	return [&mem](u32 ea, u32 size, void* out) -> bool {
		if (size == 0)
		{
			return true;
		}
		if (!mem.valid(ea, size))
		{
			return false;
		}
		const u8* src = mem.cptr(ea);
		if (src == nullptr)
		{
			return false;
		}
		std::memcpy(out, src, size);
		return true;
	};
}

// Build an `AddressContext` whose reads are served from `mem`. The caller fills
// in the memory sizes and iomap its setup requires; the read callback is wired
// here so a resolved draw can be walked end to end without a renderer.
inline AddressContext make_memory_address_context(const memory::MemorySpace& mem, u32 local_mem_size = 0,
                                                  u32 main_mem_size = 0, const RsxIomapTable* iomap = nullptr)
{
	AddressContext ctx;
	ctx.local_mem_size = local_mem_size;
	ctx.main_mem_size = main_mem_size;
	ctx.iomap = iomap;
	ctx.read_bytes = memory_read_bytes(mem);
	return ctx;
}

} // namespace cellforge::rsx
