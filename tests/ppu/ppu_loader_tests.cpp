#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/device/device_registry.h"
#include "../../src/device/fnid.h"
#include "../../src/emulator/devices.h"
#include "../../src/emulator/emulator.h"
#include "../../src/ppu/interpreter.h"
#include "../../src/ppu/loader.h"
#include "../../src/ppu/state.h"
#include "../../src/memory/memory_space.h"
#include "test_helpers.h"

using namespace cellforge::ppu;
using cellforge::memory::MemorySpace;

namespace {

std::vector<u8> read_file(const std::string& name)
{
	std::ifstream f(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/" + name, std::ios::binary);
	EXPECT_TRUE(f.good()) << "missing fixture " << name;
	std::vector<u8> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	return data;
}

// --- minimal big-endian ELF64/EM_PPC64 builder for synthetic loader tests ---

void put_u16(std::vector<u8>& v, std::size_t at, u16 value)
{
	v[at] = static_cast<u8>(value >> 8);
	v[at + 1] = static_cast<u8>(value);
}

void put_u32(std::vector<u8>& v, std::size_t at, u32 value)
{
	v[at] = static_cast<u8>(value >> 24);
	v[at + 1] = static_cast<u8>(value >> 16);
	v[at + 2] = static_cast<u8>(value >> 8);
	v[at + 3] = static_cast<u8>(value);
}

void put_u64(std::vector<u8>& v, std::size_t at, u64 value)
{
	for (u32 i = 0; i < 8; i++)
	{
		v[at + i] = static_cast<u8>(value >> (8 * (7 - i)));
	}
}

// One PT_LOAD at `vaddr` holding `filesz` bytes (from `payload`) mapped with
// memsz `memsz`, a 64-byte ELF64 header, a single 56-byte program header, and
// entry `entry`. Segment data starts at 64 + 56 = 120.
std::vector<u8> build_elf(u64 entry, u64 vaddr, u64 filesz, u64 memsz,
                          const std::vector<u8>& payload, u16 machine = 21, u16 etype = 2)
{
	std::vector<u8> v;
	v.resize(120 + filesz);
	if (payload.size() < filesz)
	{
		return {};
	}

	// ELF64 identification (16 bytes).
	v[0] = 0x7f; v[1] = 'E'; v[2] = 'L'; v[3] = 'F';
	v[4] = 2; // ELFCLASS64
	v[5] = 2; // big-endian
	v[6] = 1; // EV_CURRENT
	put_u16(v, 16, etype);
	put_u16(v, 18, machine);
	put_u32(v, 20, 1); // e_version
	put_u64(v, 24, entry);
	put_u64(v, 32, 64);  // e_phoff
	put_u64(v, 40, 0);   // e_shoff
	put_u32(v, 48, 0);   // e_flags
	put_u16(v, 52, 64);  // e_ehsize
	put_u16(v, 54, 56);  // e_phentsize
	put_u16(v, 56, 1);   // e_phnum

	// Program header at 64.
	const std::size_t ph = 64;
	put_u32(v, ph + 0, 1);   // PT_LOAD
	put_u32(v, ph + 4, 5);   // R+X
	put_u64(v, ph + 8, 120);
	put_u64(v, ph + 16, vaddr);
	put_u64(v, ph + 24, vaddr);
	put_u64(v, ph + 32, filesz);
	put_u64(v, ph + 40, memsz);
	put_u64(v, ph + 48, 4);

	// Payload.
	for (u64 i = 0; i < filesz; i++)
	{
		v[120 + i] = payload[static_cast<std::size_t>(i)];
	}
	return v;
}

// One RX segment holding `code_size` bytes at `code_vaddr` and one RW segment
// holding an ELFv1 function descriptor `{ code, toc }` at `descriptor_vaddr`.
// e_entry names the descriptor.
std::vector<u8> build_opd_elf(u32 code, u32 toc, u64 code_vaddr, u64 descriptor_vaddr,
                              u64 code_size = 0x10)
{
	const std::size_t phoff = 64;
	const std::size_t phnum = 2;
	const std::size_t code_off = phoff + phnum * 56;
	const std::size_t descriptor_off = code_off + static_cast<std::size_t>(code_size);
	std::vector<u8> v(descriptor_off + 8);

	v[0] = 0x7f; v[1] = 'E'; v[2] = 'L'; v[3] = 'F';
	v[4] = 2; // ELFCLASS64
	v[5] = 2; // big-endian
	v[6] = 1; // EV_CURRENT
	put_u16(v, 16, 2);  // ET_EXEC
	put_u16(v, 18, 21); // EM_PPC64
	put_u32(v, 20, 1);  // e_version
	put_u64(v, 24, descriptor_vaddr);
	put_u64(v, 32, phoff);
	put_u32(v, 48, 0);
	put_u16(v, 52, 64);
	put_u16(v, 54, 56);
	put_u16(v, 56, 2);

	// RX segment.
	const std::size_t ph0 = phoff;
	put_u32(v, ph0 + 0, 1); // PT_LOAD
	put_u32(v, ph0 + 4, 5); // R+X
	put_u64(v, ph0 + 8, code_off);
	put_u64(v, ph0 + 16, code_vaddr);
	put_u64(v, ph0 + 24, code_vaddr);
	put_u64(v, ph0 + 32, code_size);
	put_u64(v, ph0 + 40, code_size);
	put_u64(v, ph0 + 48, 4);

	// RW segment holding the function descriptor.
	const std::size_t ph1 = phoff + 56;
	put_u32(v, ph1 + 0, 1); // PT_LOAD
	put_u32(v, ph1 + 4, 6); // R+W
	put_u64(v, ph1 + 8, descriptor_off);
	put_u64(v, ph1 + 16, descriptor_vaddr);
	put_u64(v, ph1 + 24, descriptor_vaddr);
	put_u64(v, ph1 + 32, 8);
	put_u64(v, ph1 + 40, 8);
	put_u64(v, ph1 + 48, 4);

	for (u64 i = 0; i < code_size; i++)
	{
		v[code_off + static_cast<std::size_t>(i)] = 0x60; // nop
	}
	put_u32(v, descriptor_off, code);
	put_u32(v, descriptor_off + 4, toc);
	return v;
}

struct ImportSpec
{
	std::string library;
	u32 fnid = 0;
	u32 stub = 0;
	bool zero_function_count = false;
};

// One RX PT_LOAD at 0x10000 holding `code` at the entry, every stub word at
// 0x10100+, and the four import tables: names at 0x10200, FNIDs at 0x10300,
// FSTUBs at 0x10400, `.lib.stub` entries at 0x10500. A PT_PS3_PRX_PARAM header
// points at a 0x40-byte parameter blob after the segment.
std::vector<u8> build_import_elf(const std::vector<u8>& code, const std::vector<ImportSpec>& imports)
{
	constexpr std::size_t phoff = 64;
	constexpr std::size_t phnum = 2;
	constexpr std::size_t code_off = phoff + phnum * 56;
	constexpr u64 code_vaddr = 0x10000;
	const std::size_t segment_size = 0x500 + imports.size() * 0x2c;
	const std::size_t param_off = code_off + segment_size;

	std::vector<u8> v(param_off + 0x40);

	v[0] = 0x7f; v[1] = 'E'; v[2] = 'L'; v[3] = 'F';
	v[4] = 2; // ELFCLASS64
	v[5] = 2; // big-endian
	v[6] = 1; // EV_CURRENT
	put_u16(v, 16, 2);  // ET_EXEC
	put_u16(v, 18, 21); // EM_PPC64
	put_u32(v, 20, 1);  // e_version
	put_u64(v, 24, code_vaddr);
	put_u64(v, 32, phoff);
	put_u32(v, 48, 0);
	put_u16(v, 52, 64);
	put_u16(v, 54, 56);
	put_u16(v, 56, phnum);

	const std::size_t ph0 = phoff;
	put_u32(v, ph0 + 0, 1); // PT_LOAD
	put_u32(v, ph0 + 4, 5); // R+X
	put_u64(v, ph0 + 8, code_off);
	put_u64(v, ph0 + 16, code_vaddr);
	put_u64(v, ph0 + 24, code_vaddr);
	put_u64(v, ph0 + 32, segment_size);
	put_u64(v, ph0 + 40, segment_size);
	put_u64(v, ph0 + 48, 4);

	const std::size_t ph1 = phoff + 56;
	put_u32(v, ph1 + 0, 0x60000002); // PT_PS3_PRX_PARAM
	put_u32(v, ph1 + 4, 0);
	put_u64(v, ph1 + 8, param_off);
	put_u64(v, ph1 + 16, 0x20000);
	put_u64(v, ph1 + 24, 0x20000);
	put_u64(v, ph1 + 32, 0x40);
	put_u64(v, ph1 + 40, 0x40);
	put_u64(v, ph1 + 48, 4);

	for (std::size_t i = 0; i < code.size() && i < 0x100; i++)
	{
		v[code_off + i] = code[i];
	}

	for (std::size_t i = 0; i < imports.size(); i++)
	{
		const ImportSpec& spec = imports[i];
		const std::size_t stub_rel = spec.stub - static_cast<u32>(code_vaddr);
		EXPECT_LT(stub_rel, 0x200u) << spec.library;
		if (stub_rel >= 0x200)
		{
			continue;
		}
		put_u32(v, code_off + stub_rel, 0x60000000); // nop

		const u32 name_vaddr = 0x10200 + static_cast<u32>(i) * 0x20;
		const u32 fnid_vaddr = 0x10300 + static_cast<u32>(i) * 4;
		const u32 fstub_vaddr = 0x10400 + static_cast<u32>(i) * 4;
		const u32 libstub_vaddr = 0x10500 + static_cast<u32>(i) * 0x2c;

		EXPECT_LT(spec.library.size(), 0x20u);
		const std::size_t name_len = spec.library.size() < 0x1f ? spec.library.size() : 0x1f;
		for (std::size_t c = 0; c < name_len; c++)
		{
			v[code_off + (name_vaddr - code_vaddr) + c] = static_cast<u8>(spec.library[c]);
		}
		put_u32(v, code_off + (fnid_vaddr - code_vaddr), spec.fnid);
		put_u32(v, code_off + (fstub_vaddr - code_vaddr), spec.stub);

		const std::size_t lib = code_off + (libstub_vaddr - code_vaddr);
		v[lib] = 0x2c; // struct size
		put_u16(v, lib + 2, 1); // version
		put_u16(v, lib + 4, 9); // attribute
		put_u16(v, lib + 6, spec.zero_function_count ? 0 : 1);
		put_u32(v, lib + 0x10, name_vaddr);
		put_u32(v, lib + 0x14, fnid_vaddr);
		put_u32(v, lib + 0x18, fstub_vaddr);
	}

	put_u32(v, param_off, 0x40);
	put_u32(v, param_off + 4, 0x1b434cec);
	put_u32(v, param_off + 24, 0x10500);
	put_u32(v, param_off + 28, 0x10500 + static_cast<u32>(imports.size()) * 0x2c);
	return v;
}

void append_word(std::vector<u8>& v, u32 word)
{
	v.push_back(static_cast<u8>(word >> 24));
	v.push_back(static_cast<u8>(word >> 16));
	v.push_back(static_cast<u8>(word >> 8));
	v.push_back(static_cast<u8>(word));
}

} // namespace

// ---------------------------------------------------------------------------
// Real fixture
// ---------------------------------------------------------------------------

TEST(PpuElfLoader, LoadsHomebrew)
{
	const auto elf = read_file("homebrew.elf");
	ASSERT_FALSE(elf.empty());
	MemorySpace mem;
	PpuState st{mem};

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.entry, 0x100u);
	EXPECT_EQ(r.loaded_segments, 1u);
	EXPECT_EQ(r.loaded_bytes, 20u);
	EXPECT_EQ(st.nia, 0x100u);

	// Code bytes must land in main memory exactly as in the file segment.
	for (u32 i = 0; i < 20; i++)
	{
		EXPECT_EQ(mem.raw()[0x100 + i], elf[120 + i]) << "byte " << i;
	}
	// addi r3, r0, 6 at the entry point.
	EXPECT_EQ(mem.raw()[0x100], 0x38u);
	EXPECT_EQ(mem.raw()[0x101], 0x60u);
}

TEST(PpuElfLoader, ResolvesFunctionDescriptorEntry)
{
	std::vector<u8> elf = build_opd_elf(0x1022c, 0x48f00, 0x10200, 0x40250, 0x40);
	MemorySpace mem;
	PpuState st{mem};

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.entry, 0x1022cu);
	EXPECT_EQ(st.nia, 0x1022cu);
	EXPECT_EQ(st.gpr[2], 0x48f00u);
	EXPECT_EQ(r.loaded_segments, 2u);
	EXPECT_EQ(mem.raw()[0x10200], 0x60u);
}

TEST(PpuElfLoader, RejectsDescriptorWithNonExecutableCode)
{
	std::vector<u8> elf = build_opd_elf(0x9000, 0x48f00, 0x10000, 0x40000);
	MemorySpace mem;
	PpuState st{mem};
	st.nia = 0x1234;

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("executable"), std::string::npos);
	EXPECT_EQ(st.nia, 0x1234u);
	EXPECT_EQ(mem.raw()[0x10000], 0u);
}

// ---------------------------------------------------------------------------
// Running the homebrew end to end
// ---------------------------------------------------------------------------

TEST(PpuElfLoader, RunsHomebrewToSyscall)
{
	const auto elf = read_file("homebrew.elf");
	ASSERT_FALSE(elf.empty());
	MemorySpace mem;
	PpuState st{mem};
	ASSERT_TRUE(ppu_load_elf(st, elf.data(), elf.size()).ok);

	const PpuRunResult run = ppu_run(st, 64);

	EXPECT_TRUE(run.halted);
	EXPECT_FALSE(run.illegal);
	EXPECT_FALSE(run.step_limit);
	EXPECT_EQ(run.steps, 5u); // addi, addi, mullw, addi, sc
	EXPECT_EQ(st.syscall, 3u); // sys_process_exit
	EXPECT_EQ(st.gpr[3], 42u); // 6 * 7 -> exit status
	EXPECT_EQ(st.gpr[4], 7u);
	EXPECT_EQ(st.nia, 0x110u); // the sc itself
}

// ---------------------------------------------------------------------------
// Import stubs (.lib.stub / PT_PS3_PRX_PARAM)
// ---------------------------------------------------------------------------

TEST(PpuElfLoader, ParsesImportStubTable)
{
	const u32 fnid = 0x12345678;
	const std::vector<u8> elf =
	    build_import_elf(std::vector<u8>(4, 0x60), {{"cellTest", fnid, 0x10100, false}});
	MemorySpace mem;
	PpuState st{mem};

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_EQ(r.imports.size(), 1u);
	EXPECT_EQ(r.imports[0].library, "cellTest");
	EXPECT_EQ(r.imports[0].fnid, fnid);
	EXPECT_EQ(r.imports[0].stub, 0x10100u);
}

TEST(PpuElfLoader, DerivesZeroFunctionCountsFromTableSpans)
{
	const u32 fnid_a = 0x11111111;
	const u32 fnid_b = 0x22222222;
	const std::vector<u8> elf = build_import_elf(
	    std::vector<u8>(4, 0x60),
	    {{"libA", fnid_a, 0x10100, true}, {"libB", fnid_b, 0x10104, false}});
	MemorySpace mem;
	PpuState st{mem};

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_EQ(r.imports.size(), 2u);
	EXPECT_EQ(r.imports[0].library, "libA");
	EXPECT_EQ(r.imports[0].fnid, fnid_a);
	EXPECT_EQ(r.imports[1].library, "libB");
	EXPECT_EQ(r.imports[1].fnid, fnid_b);
}

TEST(PpuElfLoader, RejectsMalformedProcessParameter)
{
	std::vector<u8> elf =
	    build_import_elf(std::vector<u8>(4, 0x60), {{"cellTest", 1, 0x10100, false}});
	elf[elf.size() - 0x40 + 4] ^= 0x01; // break the parameter magic
	MemorySpace mem;
	PpuState st{mem};
	st.nia = 0x1234;

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("magic"), std::string::npos);
	EXPECT_EQ(st.nia, 0x1234u);
}

TEST(PpuElfLoader, BootsThroughImportStubToLinkRegister)
{
	const u32 fnid = cellforge::device::generate_fnid("testExport");
	std::vector<u8> code;
	append_word(code, testutil::b_form(0x100, false, true)); // bl 0x10100
	append_word(code, testutil::d_form(14, 11, 0, 3));       // li r11, 3
	append_word(code, testutil::sc_form());
	const std::vector<u8> elf = build_import_elf(code, {{"cellTest", fnid, 0x10100, false}});

	cellforge::EmulatedDevices devices;
	auto module = std::make_unique<cellforge::device::Module>("cellTest");
	ASSERT_TRUE(module->add("testExport", [](const cellforge::device::CallContext&,
	                                        const cellforge::device::CallArgs&) { return 42u; }));
	ASSERT_TRUE(devices.registry().register_module(std::move(module)));

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 64, &devices);
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_TRUE(r.loaded);
	EXPECT_EQ(r.imports, 1u);
	ASSERT_NE(devices.far_jumps().find(0x10100), nullptr);
	EXPECT_TRUE(devices.far_jumps().find(0x10100)->return_via_lr);
	EXPECT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 42);
	EXPECT_EQ(r.steps, 4u); // bl, import call, li r11, sc
	EXPECT_FALSE(r.illegal);
}

TEST(PpuElfLoader, ReportsAnUnresolvedImport)
{
	const u32 fnid = cellforge::device::generate_fnid("testExport");
	std::vector<u8> code;
	append_word(code, testutil::b_form(0x100, false, true));
	const std::vector<u8> elf = build_import_elf(code, {{"cellTest", fnid, 0x10100, false}});

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 64);
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_TRUE(r.illegal);
	EXPECT_FALSE(r.memory_fault);
	EXPECT_EQ(r.illegal_pc, 0x10100u);
	EXPECT_EQ(r.steps, 1u); // the branch; the unresolved stub consumes no step

	std::ostringstream expected;
	expected << "cellTest:0x" << std::hex << std::setw(8) << std::setfill('0') << fnid;
	EXPECT_EQ(r.unresolved_import, expected.str());
}

TEST(PpuElfLoader, ResolvesNetworkingStartupImportsWithoutWedging)
{
	struct NetworkImport
	{
		std::string library;
		u32 fnid;
	};

	const NetworkImport imports[] = {
	    {"sys_net", cellforge::device::generate_fnid("sys_net_initialize_network_ex")},
	    {"cellNetCtl", cellforge::device::generate_fnid("cellNetCtlInit")},
	};

	for (const NetworkImport& spec : imports)
	{
		SCOPED_TRACE(spec.library);
		std::vector<u8> code;
		append_word(code, testutil::b_form(0x100, false, true));
		append_word(code, testutil::d_form(14, 11, 0, 3));
		append_word(code, testutil::sc_form());
		const std::vector<u8> elf = build_import_elf(code, {{spec.library, spec.fnid, 0x10100, false}});

		const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 64);
		ASSERT_TRUE(r.ok) << r.error;
		EXPECT_TRUE(r.loaded);
		EXPECT_EQ(r.imports, 1u);
		EXPECT_TRUE(r.exited);
		EXPECT_EQ(r.exit_code, 0);
		EXPECT_EQ(r.steps, 4u);
		EXPECT_FALSE(r.illegal);
		EXPECT_FALSE(r.step_limit);
		EXPECT_TRUE(r.unresolved_import.empty());
	}
}

// ---------------------------------------------------------------------------
// Synthetic negative / edge cases
// ---------------------------------------------------------------------------

TEST(PpuElfLoader, RejectsBadMagic)
{
	MemorySpace mem;
	PpuState st{mem};
	st.nia = 0x1234;

	std::vector<u8> bad = build_elf(0x100, 0x100, 0x10, 0x10, std::vector<u8>(0x10, 0));
	bad[0] = 0x00; // no 0x7f
	const PpuLoadResult r = ppu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("magic"), std::string::npos);
	EXPECT_EQ(st.nia, 0x1234u); // untouched on failure
}

TEST(PpuElfLoader, RejectsWrongClass)
{
	MemorySpace mem;
	PpuState st{mem};
	// ELF32 class byte at offset 4.
	std::vector<u8> bad = build_elf(0x100, 0x100, 0x10, 0x10, std::vector<u8>(0x10, 0));
	bad[4] = 1;
	const PpuLoadResult r = ppu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("ELF64"), std::string::npos);
}

TEST(PpuElfLoader, RejectsWrongMachine)
{
	MemorySpace mem;
	PpuState st{mem};
	std::vector<u8> bad = build_elf(0x100, 0x100, 0x10, 0x10, std::vector<u8>(0x10, 0), 3 /* EM_386 */);
	const PpuLoadResult r = ppu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("e_machine"), std::string::npos);
}

TEST(PpuElfLoader, RejectsNonExec)
{
	MemorySpace mem;
	PpuState st{mem};
	std::vector<u8> bad = build_elf(0x100, 0x100, 0x10, 0x10, std::vector<u8>(0x10, 0), 21, 1 /* ET_REL */);
	const PpuLoadResult r = ppu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("ET_EXEC"), std::string::npos);
}

TEST(PpuElfLoader, RejectsTruncatedFile)
{
	MemorySpace mem;
	PpuState st{mem};
	// Segment data lives at 120..140 in homebrew.elf; truncate mid-code.
	const auto elf = read_file("homebrew.elf");
	ASSERT_FALSE(elf.empty());
	const std::vector<u8> truncated(elf.begin(), elf.begin() + 130);
	const PpuLoadResult r = ppu_load_elf(st, truncated.data(), truncated.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("file range"), std::string::npos);
}

TEST(PpuElfLoader, RejectsOutOfRangeSegment)
{
	MemorySpace mem;
	PpuState st{mem};
	// vaddr + memsz beyond the 256 MiB main RAM.
	std::vector<u8> bad = build_elf(0x10000000, 0x10000000, 0x10, 0x10, std::vector<u8>(0x10, 0));
	const PpuLoadResult r = ppu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("main memory"), std::string::npos);
}

TEST(PpuElfLoader, BssTailIsZeroFilled)
{
	// 0x10 code bytes at vaddr 0x20, memsz 0x30: the extra 0x20 bytes
	// (0x30..0x4F) must come out zero.
	std::vector<u8> payload(0x10, 0xAB);
	MemorySpace mem;
	PpuState st{mem};
	std::vector<u8> elf = build_elf(0x20, 0x20, 0x10, 0x30, payload);
	ASSERT_EQ(elf.size(), 120 + 0x10u);

	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.loaded_bytes, 0x10u);

	// Code bytes preserved.
	for (u32 i = 0; i < 0x10; i++)
	{
		EXPECT_EQ(mem.raw()[0x20 + i], 0xAB) << "code byte " << i;
	}
	// BSS bytes zeroed.
	for (u32 i = 0x30; i < 0x50; i++)
	{
		EXPECT_EQ(mem.raw()[i], 0u) << "bss byte " << i;
	}
}

TEST(PpuElfLoader, SkipsNonLoadSegments)
{
	// Two program headers: a PT_LOAD then a PT_NOTE above it. The note is not
	// mappable and must be ignored, leaving 1 loaded segment and 0x10 bytes.
	// phdrs live at 64..120 and 120..176; payload follows at 176.
	std::vector<u8> payload(0x10, 0xCD);
	std::vector<u8> elf = build_elf(0x20, 0x20, 0x10, 0x10, payload);
	// Move the payload past a second 56-byte phdr.
	elf.resize(176 + 0x10);
	for (u32 i = 0; i < 0x10; i++)
	{
		elf[176 + i] = payload[i];
	}
	put_u64(elf, 64 + 8, 176); // first PT_LOAD now reads from 176

	// Second program header (PT_NOTE) at 120.
	put_u32(elf, 64 + 56 + 0, 4);  // PT_NOTE
	put_u32(elf, 64 + 56 + 4, 0);  // flags
	put_u64(elf, 64 + 56 + 8, 200);
	put_u64(elf, 64 + 56 + 16, 0xf000);
	put_u64(elf, 64 + 56 + 32, 8);
	put_u64(elf, 64 + 56 + 40, 8);
	put_u64(elf, 64 + 56 + 48, 4);
	put_u16(elf, 56, 2); // e_phnum

	MemorySpace mem;
	PpuState st{mem};
	const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.loaded_segments, 1u);
	EXPECT_EQ(r.loaded_bytes, 0x10u);
	EXPECT_EQ(mem.raw()[0x20], 0xCDu);
	EXPECT_EQ(mem.raw()[0x20 + 0x0f], 0xCDu);
}

TEST(PpuElfLoader, SingleFieldHeaderMutationsAreRejected)
{
	const std::vector<u8> base = build_elf(0x100, 0x100, 0x10, 0x10, std::vector<u8>(0x10, 0));
	const auto reject = [](const std::vector<u8>& elf) {
		MemorySpace mem;
		PpuState st{mem};
		const PpuLoadResult r = ppu_load_elf(st, elf.data(), elf.size());
		EXPECT_FALSE(r.ok);
		EXPECT_FALSE(r.error.empty());
	};

	std::vector<u8> elf = base;
	put_u64(elf, 32, 0xffffffffffffffffull);
	reject(elf);

	elf = base;
	put_u16(elf, 56, 0xffffu);
	reject(elf);

	elf = base;
	put_u64(elf, 64 + 8, 0xffffffffffffffffull);
	reject(elf);

	elf = base;
	put_u64(elf, 64 + 32, 0xffffffffffffffffull);
	reject(elf);

	elf = base;
	put_u64(elf, 64 + 40, 0xffffffffffffffffull);
	reject(elf);
}