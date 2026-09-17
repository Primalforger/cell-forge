#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/ppu/interpreter.h"
#include "../../src/ppu/loader.h"
#include "../../src/ppu/state.h"
#include "../../src/memory/memory_space.h"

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