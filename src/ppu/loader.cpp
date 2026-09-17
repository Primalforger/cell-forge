#include "loader.h"

#include "../memory/memory_space.h"

#include <cstring>

namespace cellforge::ppu {

namespace {

// Minimal big-endian ELF64 reader helpers. ppu_types.h provides the
// u8/u16/u32/u64 typedefs.
u16 read_u16(const u8* p)
{
	return static_cast<u16>((static_cast<u16>(p[0]) << 8) | static_cast<u16>(p[1]));
}

u32 read_u32(const u8* p)
{
	return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
	       (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

u64 read_u64(const u8* p)
{
	u64 v = 0;
	for (u32 i = 0; i < 8; i++)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

// ELF constants (ELF64, big-endian ordering).
constexpr u8 el_ei_magic0 = 0x7f;
constexpr u8 el_ei_magic1 = 'E';
constexpr u8 el_ei_magic2 = 'L';
constexpr u8 el_ei_magic3 = 'F';
constexpr u8 el_elf_class64 = 2; // EI_CLASS
constexpr u8 el_elf_data2 = 2;   // EI_DATA: 2's complement, big-endian
constexpr u8 el_elf_version1 = 1; // EI_VERSION
constexpr u16 el_et_exec = 2;
constexpr u16 el_em_ppc64 = 21;
constexpr u32 el_pt_load = 1;

// ELF64 header field offsets.
constexpr std::size_t el_off_e_type = 16;
constexpr std::size_t el_off_e_machine = 18;
constexpr std::size_t el_off_e_entry = 24;
constexpr std::size_t el_off_e_phoff = 32;
constexpr std::size_t el_off_e_phentsize = 54;
constexpr std::size_t el_off_e_phnum = 56;

// ELF64 program header field offsets (relative to each entry).
constexpr std::size_t el_off_p_type = 0;
constexpr std::size_t el_off_p_offset = 8;
constexpr std::size_t el_off_p_vaddr = 16;
constexpr std::size_t el_off_p_filesz = 32;
constexpr std::size_t el_off_p_memsz = 40;

} // namespace

PpuLoadResult ppu_load_elf(PpuState& state, const u8* elf, std::size_t size)
{
	PpuLoadResult result;

	if (elf == nullptr || size < el_off_e_phnum + 2)
	{
		result.error = "input too small to be an ELF header";
		return result;
	}

	// ---- ELF identification --------------------------------------------
	if (elf[0] != el_ei_magic0 || elf[1] != el_ei_magic1 || elf[2] != el_ei_magic2 || elf[3] != el_ei_magic3)
	{
		result.error = "not an ELF (bad magic)";
		return result;
	}
	if (elf[4] != el_elf_class64)
	{
		result.error = "not an ELF64 image";
		return result;
	}
	if (elf[5] != el_elf_data2)
	{
		result.error = "image is not big-endian";
		return result;
	}
	if (elf[6] != el_elf_version1)
	{
		result.error = "unsupported ELF version";
		return result;
	}

	// ---- Header fields ------------------------------------------------
	const u16 e_type = read_u16(elf + el_off_e_type);
	const u16 e_machine = read_u16(elf + el_off_e_machine);
	if (e_type != el_et_exec)
	{
		result.error = "unsupported ELF type (only ET_EXEC executables)";
		return result;
	}
	if (e_machine != el_em_ppc64)
	{
		result.error = "unsupported e_machine (expected 21 / EM_PPC64)";
		return result;
	}

	const u64 e_entry = read_u64(elf + el_off_e_entry);
	const u64 e_phoff = read_u64(elf + el_off_e_phoff);
	const u16 phentsize = read_u16(elf + el_off_e_phentsize);
	const u16 phnum = read_u16(elf + el_off_e_phnum);
	if (phentsize < 56)
	{
		result.error = "program headers smaller than Elf64_Phdr";
		return result;
	}
	if (phnum > 0 && (e_phoff > size || e_phoff + static_cast<std::size_t>(phnum) * phentsize > size))
	{
		result.error = "program header table out of range";
		return result;
	}

	// ---- Validate every program header up front ------------------------
	struct Segment
	{
		u64 offset;
		u64 vaddr;
		u64 filesz;
		u64 memsz;
	};

	static constexpr u64 ram_limit = memory::MemorySpace::kRamSize; // 256 MiB
	Segment segments[16];
	std::size_t segment_count = 0;

	for (u32 ph = 0; ph < phnum; ph++)
	{
		const u8* p = elf + e_phoff + static_cast<std::size_t>(ph) * phentsize;
		const u32 p_type = read_u32(p + el_off_p_type);
		if (p_type != el_pt_load)
		{
			continue; // PT_NOTE / PT_DYNAMIC etc. do not map memory.
		}

		const u64 p_offset = read_u64(p + el_off_p_offset);
		const u64 p_vaddr = read_u64(p + el_off_p_vaddr);
		const u64 p_filesz = read_u64(p + el_off_p_filesz);
		const u64 p_memsz = read_u64(p + el_off_p_memsz);

		if (p_memsz < p_filesz)
		{
			result.error = "PT_LOAD segment has memsz < filesz";
			return result;
		}
		if (p_memsz > ram_limit || p_vaddr > ram_limit || p_vaddr + p_memsz > ram_limit)
		{
			result.error = "PT_LOAD segment exceeds main memory";
			return result;
		}
		if (p_filesz > 0 && (p_offset > size || p_offset + p_filesz > size))
		{
			result.error = "PT_LOAD segment data out of file range";
			return result;
		}
		if (segment_count >= 16)
		{
			result.error = "too many PT_LOAD segments";
			return result;
		}
		segments[segment_count++] = {p_offset, p_vaddr, p_filesz, p_memsz};
	}

	// ---- Copy segments into main memory -------------------------------
	std::size_t loaded_bytes = 0;
	for (std::size_t i = 0; i < segment_count; i++)
	{
		const Segment& s = segments[i];
		if (s.filesz > 0)
		{
			std::memcpy(state.mem.ptr(static_cast<u32>(s.vaddr)), elf + s.offset, s.filesz);
			loaded_bytes += static_cast<std::size_t>(s.filesz);
		}
		const u64 tail = s.memsz - s.filesz;
		if (tail > 0)
		{
			// BSS: the memory space is zeroed on construction, but explicit
			// writes make the invariant robust to reused spaces.
			std::memset(state.mem.ptr(static_cast<u32>(s.vaddr) + static_cast<u32>(s.filesz)), 0, tail);
		}
	}

	result.ok = true;
	result.entry = e_entry;
	result.loaded_segments = segment_count;
	result.loaded_bytes = loaded_bytes;
	state.nia = e_entry;
	return result;
}

} // namespace cellforge::ppu