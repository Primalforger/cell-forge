#pragma once

#include "state.h"

#include <cstddef>
#include <string>
#include <vector>

namespace cellforge::ppu {

// One import declared by the image's PS3 process-parameter segment: the library
// and FNID the guest's `.sceStub.text` stub stands for, plus the stub address
// the loader would normally patch with the resolved function descriptor.
struct PpuImport
{
	std::string library;
	u32 fnid = 0;
	u32 stub = 0;
};

struct PpuSegmentInfo
{
	u64 vaddr = 0;
	u64 filesz = 0;
	u64 memsz = 0;
	bool executable = false;
};

// The image's PT_TLS image, as the PS3 process-entry ABI passes it to
// sys_initialize_tls in r8/r9/r10. The runtime copies `size` bytes from
// `vaddr` into the thread's static TLS window and zero-fills the rest of
// `mem_size`. Titles rely on this: JoJo's initializes its current allocator
// pool id to -1 (the default heap) from the first word of .tdata.
struct PpuTlsInfo
{
	bool present = false;
	u32 vaddr = 0;
	u32 size = 0;
	u32 mem_size = 0;
};

// Result of loading a PPU (PPE) executable image into a PpuState.
struct PpuLoadResult
{
	bool ok = false;
	u64 entry = 0;
	std::size_t loaded_segments = 0;
	std::size_t loaded_bytes = 0;
	std::vector<PpuSegmentInfo> segments;
	std::vector<PpuImport> imports;
	PpuTlsInfo tls;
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
// e_entry normally names an ELFv1 function descriptor in `.opd`:
// `{ u32 code, u32 toc }`. The loader resolves it to the code address and puts
// the TOC in r2. If e_entry already falls inside an executable segment it is
// used as code directly, which keeps simple hand-written fixtures bootable.
//
// If the image carries a PS3 process-parameter segment (PT_PS3_PRX_PARAM,
// type 0x60000002), its `.lib.stub` table is parsed into `imports`: one record
// per imported function, naming the library, FNID and the guest stub address
// the loader would normally patch with a resolved function descriptor. The
// tables themselves are read through their PT_LOAD vaddr mappings.
//
// On success returns ok=true with `entry` set to the resolved entry and
// `state.nia` updated to it. On any structural error returns ok=false and sets
// `error` (memory is left untouched since all validation happens up front).
PpuLoadResult ppu_load_elf(PpuState& state, const u8* elf, std::size_t size);

} // namespace cellforge::ppu