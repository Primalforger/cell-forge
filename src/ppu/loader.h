#pragma once

#include "state.h"

#include <cstddef>
#include <string>

namespace cellforge::ppu {

// Result of loading a PPU (PPE) executable image into a PpuState.
struct PpuLoadResult
{
	bool ok = false;
	u64 entry = 0;
	std::size_t loaded_segments = 0;
	std::size_t loaded_bytes = 0;
	std::string error;

	explicit operator bool() const
	{
		return ok;
	}
};

// Parses a big-endian ELF64 (e_machine == 21 / EM_PPC64) image and maps every
// PT_LOAD segment into main memory (the state's MemorySpace) at its p_vaddr.
// `state.nia` is left unmodified on failure. PT_LOAD regions with memsz >
// filesz are zero-filled (BSS); non-load segments (PT_NOTE, PT_DYNAMIC, ...)
// are ignored.
//
// On success returns ok=true with `entry` set to e_entry and `state.nia`
// updated to it. On any structural error returns ok=false and sets `error`
// (memory is left untouched since all validation happens up front).
PpuLoadResult ppu_load_elf(PpuState& state, const u8* elf, std::size_t size);

} // namespace cellforge::ppu