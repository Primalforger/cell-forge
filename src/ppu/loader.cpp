#include "loader.h"

#include "../memory/memory_space.h"

#include <cstring>
#include <vector>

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
constexpr u32 el_pt_tls = 7;
constexpr u32 el_pt_ps3_prx_param = 0x60000002;
constexpr u32 el_pf_x = 1;

// PS3 process-parameter segment (PT_PS3_PRX_PARAM). The magic is the "PRX
// parameter" tag, and the library-stub table bounds sit at +0x18/+0x1c.
constexpr u32 el_prx_param_magic = 0x1b434cec;
constexpr std::size_t el_off_prx_param_magic = 4;
constexpr std::size_t el_off_prx_libstub_start = 0x18;
constexpr std::size_t el_off_prx_libstub_end = 0x1c;
constexpr std::size_t el_prx_param_min_size = 0x20;

// One `.lib.stub` entry: a fixed prologue followed by exported pointers. The
// entry is 0x2c bytes on real PS3 images, but its size is read from byte 0.
constexpr std::size_t el_libstub_min_size = 0x1c;
constexpr std::size_t el_off_libstub_version = 2;
constexpr std::size_t el_off_libstub_num_functions = 6;
constexpr std::size_t el_off_libstub_name = 0x10;
constexpr std::size_t el_off_libstub_fnid = 0x14;
constexpr std::size_t el_off_libstub_fstub = 0x18;
constexpr std::size_t el_max_import_libraries = 4096;
constexpr u32 el_max_import_functions = 4096;
constexpr std::size_t el_max_library_name = 63;

// ELF64 header field offsets.
constexpr std::size_t el_off_e_type = 16;
constexpr std::size_t el_off_e_machine = 18;
constexpr std::size_t el_off_e_entry = 24;
constexpr std::size_t el_off_e_phoff = 32;
constexpr std::size_t el_off_e_phentsize = 54;
constexpr std::size_t el_off_e_phnum = 56;

// ELF64 program header field offsets (relative to each entry).
constexpr std::size_t el_off_p_type = 0;
constexpr std::size_t el_off_p_flags = 4;
constexpr std::size_t el_off_p_offset = 8;
constexpr std::size_t el_off_p_vaddr = 16;
constexpr std::size_t el_off_p_filesz = 32;
constexpr std::size_t el_off_p_memsz = 40;

struct Segment
{
	u64 offset;
	u64 vaddr;
	u64 filesz;
	u64 memsz;
	bool executable;
};

// Reads `len` bytes at guest address `va` from the file-backed part of a
// PT_LOAD segment. Import metadata is often not loaded as its own segment, so
// this maps vaddrs through the segment table rather than assuming one offset.
bool read_vaddr(const Segment* segments, std::size_t segment_count, const u8* elf,
                u64 va, u64 len, const u8*& out)
{
	for (std::size_t i = 0; i < segment_count; i++)
	{
		const Segment& s = segments[i];
		if (va < s.vaddr)
		{
			continue;
		}
		const u64 rel = va - s.vaddr;
		if (rel > s.filesz || len > s.filesz - rel)
		{
			continue;
		}
		out = elf + s.offset + rel;
		return true;
	}
	return false;
}

bool read_cstring(const Segment* segments, std::size_t segment_count, const u8* elf,
                  u32 va, std::string& out)
{
	out.clear();
	for (std::size_t i = 0; i < el_max_library_name + 1; i++)
	{
		const u8* p = nullptr;
		if (!read_vaddr(segments, segment_count, elf, static_cast<u64>(va) + i, 1, p))
		{
			return false;
		}
		if (*p == 0)
		{
			return true;
		}
		out.push_back(static_cast<char>(*p));
	}
	return false;
}

struct LibStub
{
	std::string name;
	u32 fnid_ptr = 0;
	u32 fstub_ptr = 0;
	u32 num_functions = 0;
};

// Parses PT_PS3_PRX_PARAM's library table into import stubs. Every address in
// the table is a guest vaddr; the tables themselves are usually in `.rodata`
// and `.data`, not in the parameter segment.
bool parse_imports(const Segment* segments, std::size_t segment_count, const u8* elf,
                   std::size_t size, u64 param_offset, u64 param_filesz,
                   std::vector<PpuImport>& imports, std::string& error)
{
	if (param_filesz < el_prx_param_min_size || param_offset > size ||
	    param_filesz > size - param_offset)
	{
		error = "process parameter segment is truncated";
		return false;
	}

	const u8* param = elf + param_offset;
	if (read_u32(param + el_off_prx_param_magic) != el_prx_param_magic)
	{
		error = "process parameter magic mismatch";
		return false;
	}

	const u32 libstub_start = read_u32(param + el_off_prx_libstub_start);
	const u32 libstub_end = read_u32(param + el_off_prx_libstub_end);
	if (libstub_end < libstub_start)
	{
		error = "process parameter library table range is invalid";
		return false;
	}

	std::vector<LibStub> libraries;
	u64 va = libstub_start;
	while (va < libstub_end)
	{
		const u8* p = nullptr;
		if (!read_vaddr(segments, segment_count, elf, va, 1, p))
		{
			error = "library stub table is not file-backed";
			return false;
		}
		const u32 struct_size = *p;
		if (struct_size == 0)
		{
			break;
		}
		if (struct_size < el_libstub_min_size)
		{
			error = "library stub entry is smaller than its fixed fields";
			return false;
		}
		if (va + struct_size > libstub_end)
		{
			error = "library stub entry exceeds the table";
			return false;
		}
		if (!read_vaddr(segments, segment_count, elf, va, struct_size, p))
		{
			error = "library stub entry is not file-backed";
			return false;
		}
		if (libraries.size() >= el_max_import_libraries)
		{
			error = "too many import libraries";
			return false;
		}

		const u32 version = read_u16(p + el_off_libstub_version);
		if (version != 1)
		{
			error = "unsupported library stub version";
			return false;
		}

		LibStub lib;
		lib.num_functions = read_u16(p + el_off_libstub_num_functions);
		lib.fnid_ptr = read_u32(p + el_off_libstub_fnid);
		lib.fstub_ptr = read_u32(p + el_off_libstub_fstub);
		const u32 name_ptr = read_u32(p + el_off_libstub_name);
		if (!read_cstring(segments, segment_count, elf, name_ptr, lib.name) || lib.name.empty())
		{
			error = "import library name is not readable";
			return false;
		}
		libraries.push_back(std::move(lib));
		va += struct_size;
	}

	// PSL1GHT-style images leave num_functions as zero. The two tables are
	// laid out in different library orders, so each library is bounded by a
	// table start in at least one of them. Use the smaller span when both are
	// available, and the parameter segment's table start as the NID fallback,
	// mirroring how RPCS3 resolves a zero count.
	std::vector<u32> fnid_starts;
	std::vector<u32> fstub_starts;
	for (const LibStub& lib : libraries)
	{
		if (lib.num_functions == 0)
		{
			continue;
		}
		if (lib.fnid_ptr != 0)
		{
			fnid_starts.push_back(lib.fnid_ptr);
		}
		if (lib.fstub_ptr != 0)
		{
			fstub_starts.push_back(lib.fstub_ptr);
		}
	}

	auto span_count = [](u32 start, const std::vector<u32>& starts, u32 fallback) -> u32 {
		if (start == 0)
		{
			return 0;
		}
		u32 end = fallback;
		for (u32 candidate : starts)
		{
			if (candidate > start && (end == 0 || candidate < end))
			{
				end = candidate;
			}
		}
		if (end <= start || (end - start) % 4 != 0)
		{
			return 0;
		}
		const u32 count = (end - start) / 4;
		return count <= el_max_import_functions ? count : 0;
	};

	for (LibStub& lib : libraries)
	{
		if (lib.num_functions != 0)
		{
			continue;
		}
		const u32 by_fnid = span_count(lib.fnid_ptr, fnid_starts, libstub_start);
		const u32 by_fstub = span_count(lib.fstub_ptr, fstub_starts, 0);
		u32 count = 0;
		if (by_fnid != 0 && by_fstub != 0)
		{
			count = by_fnid < by_fstub ? by_fnid : by_fstub;
		}
		else
		{
			count = by_fnid != 0 ? by_fnid : by_fstub;
		}
		if (count == 0)
		{
			error = "cannot determine import count for library '" + lib.name + "'";
			return false;
		}
		lib.num_functions = count;
	}

	for (const LibStub& lib : libraries)
	{
		if (lib.num_functions > el_max_import_functions)
		{
			error = "import library '" + lib.name + "' declares too many functions";
			return false;
		}

		const u64 table_bytes = static_cast<u64>(lib.num_functions) * 4;
		const u8* fnids = nullptr;
		const u8* fstubs = nullptr;
		if (!read_vaddr(segments, segment_count, elf, lib.fnid_ptr, table_bytes, fnids))
		{
			error = "FNID table for import library '" + lib.name + "' is not file-backed";
			return false;
		}
		if (!read_vaddr(segments, segment_count, elf, lib.fstub_ptr, table_bytes, fstubs))
		{
			error = "stub table for import library '" + lib.name + "' is not file-backed";
			return false;
		}

		for (u32 i = 0; i < lib.num_functions; i++)
		{
			PpuImport import;
			import.library = lib.name;
			import.fnid = read_u32(fnids + static_cast<std::size_t>(i) * 4);
			import.stub = read_u32(fstubs + static_cast<std::size_t>(i) * 4);
			if (import.stub == 0 || (import.stub & 3) != 0)
			{
				error = "import stub address for library '" + lib.name + "' is invalid";
				return false;
			}
			imports.push_back(std::move(import));
		}
	}

	return true;
}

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
	static constexpr u64 ram_limit = memory::MemorySpace::kRamSize; // 256 MiB
	Segment segments[16];
	std::size_t segment_count = 0;
	bool has_prx_param = false;
	u64 prx_param_offset = 0;
	u64 prx_param_filesz = 0;
	PpuTlsInfo tls;

	for (u32 ph = 0; ph < phnum; ph++)
	{
		const u8* p = elf + e_phoff + static_cast<std::size_t>(ph) * phentsize;
		const u32 p_type = read_u32(p + el_off_p_type);
		const u32 p_flags = read_u32(p + el_off_p_flags);
		const u64 p_offset = read_u64(p + el_off_p_offset);
		const u64 p_vaddr = read_u64(p + el_off_p_vaddr);
		const u64 p_filesz = read_u64(p + el_off_p_filesz);
		const u64 p_memsz = read_u64(p + el_off_p_memsz);

		if (p_type == el_pt_ps3_prx_param)
		{
			if (p_offset > size || p_filesz > size - p_offset)
			{
				result.error = "process parameter segment data out of file range";
				return result;
			}
			if (!has_prx_param)
			{
				has_prx_param = true;
				prx_param_offset = p_offset;
				prx_param_filesz = p_filesz;
			}
			continue;
		}
		if (p_type == el_pt_tls)
		{
			if (p_filesz > p_memsz)
			{
				result.error = "PT_TLS segment has filesz > memsz";
				return result;
			}
			if (p_memsz > ram_limit || p_vaddr > ram_limit || p_vaddr + p_memsz > ram_limit)
			{
				result.error = "PT_TLS segment exceeds main memory";
				return result;
			}
			if (p_filesz > 0 && (p_offset > size || p_offset + p_filesz > size))
			{
				result.error = "PT_TLS segment data out of file range";
				return result;
			}
			tls.present = true;
			tls.vaddr = static_cast<u32>(p_vaddr);
			tls.size = static_cast<u32>(p_filesz);
			tls.mem_size = static_cast<u32>(p_memsz);
			continue;
		}
		if (p_type != el_pt_load)
		{
			continue; // PT_NOTE / PT_DYNAMIC etc. do not map memory.
		}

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
		segments[segment_count++] = {p_offset, p_vaddr, p_filesz, p_memsz, (p_flags & el_pf_x) != 0};
	}

	// ---- Resolve the entry point --------------------------------------
	//
	// PS3 PPU executables use the ELFv1 ABI: e_entry names a function
	// descriptor in `.opd`, not code. A descriptor is a pair of big-endian
	// 32-bit addresses, `{ entry, toc }`; the entry is the first instruction
	// and the TOC belongs in r2. Small hand-written fixtures may instead point
	// e_entry straight at executable code, so keep that form working when the
	// address already falls inside an executable segment.
	auto in_executable_segment = [&segments, segment_count](u64 addr) {
		for (std::size_t i = 0; i < segment_count; i++)
		{
			const Segment& s = segments[i];
			if (s.executable && addr >= s.vaddr && addr - s.vaddr < s.memsz)
			{
				return true;
			}
		}
		return false;
	};

	u64 entry = e_entry;
	u64 toc = state.gpr[2];
	if (!in_executable_segment(e_entry))
	{
		const Segment* descriptor_segment = nullptr;
		for (std::size_t i = 0; i < segment_count; i++)
		{
			const Segment& s = segments[i];
			if (e_entry >= s.vaddr && e_entry - s.vaddr < s.filesz)
			{
				descriptor_segment = &s;
				break;
			}
		}
		if (descriptor_segment == nullptr || e_entry - descriptor_segment->vaddr + 8 > descriptor_segment->filesz)
		{
			result.error = "entry point is neither executable code nor a readable function descriptor";
			return result;
		}

		const u8* descriptor = elf + descriptor_segment->offset + (e_entry - descriptor_segment->vaddr);
		const u64 code = read_u32(descriptor);
		const u64 descriptor_toc = read_u32(descriptor + 4);
		if (!in_executable_segment(code))
		{
			result.error = "function descriptor entry is not in an executable segment";
			return result;
		}
		entry = code;
		toc = descriptor_toc;
	}

	// ---- Import stubs -------------------------------------------------
	std::vector<PpuImport> imports;
	if (has_prx_param)
	{
		if (!parse_imports(segments, segment_count, elf, size, prx_param_offset,
		                   prx_param_filesz, imports, result.error))
		{
			return result;
		}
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
	result.entry = entry;
	result.loaded_segments = segment_count;
	result.loaded_bytes = loaded_bytes;
	for (std::size_t i = 0; i < segment_count; i++)
	{
		const Segment& s = segments[i];
		result.segments.push_back(PpuSegmentInfo{s.vaddr, s.filesz, s.memsz, s.executable});
	}
	result.imports = std::move(imports);
	result.tls = tls;
	state.nia = entry;
	state.gpr[2] = toc;
	return result;
}

} // namespace cellforge::ppu