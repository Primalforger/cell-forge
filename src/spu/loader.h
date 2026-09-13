#pragma once

#include "state.h"

#include <cstddef>
#include <string>

namespace cellforge::spu {

// Result of loading an SPU executable image into a SpuState.
struct SpuLoadResult
{
	bool ok = false;
	u32 entry = 0;
	std::size_t loaded_segments = 0;
	std::size_t loaded_bytes = 0;
	std::string error;

	explicit operator bool() const
	{
		return ok;
	}
};

// Parses a big-endian ELF32 (e_machine == 23 / EM_SPU) image and maps every
// PT_LOAD segment into the local store at its p_vaddr. `state.pc` is left
// unmodified on failure. PT_LOAD regions with memsz > filesz are zero-filled
// (BSS); non-load segments (PT_NOTE, PT_SHLIB, ...) are ignored.
//
// On success returns ok=true with `entry` set to e_entry and `state.pc`
// updated to it. On any structural error returns ok=false and sets `error`
// (the local store is left untouched since all validation happens up front).
SpuLoadResult spu_load_elf(SpuState& state, const u8* elf, std::size_t size);

} // namespace cellforge::spu