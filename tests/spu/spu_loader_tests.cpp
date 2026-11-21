#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/spu/interpreter.h"
#include "../../src/spu/loader.h"
#include "../../src/spu/state.h"

using namespace cellforge::spu;

namespace {

std::vector<u8> read_file(const std::string& name)
{
	std::ifstream f(std::string(CELLFORGE_TEST_DATA_DIR) + "/" + name, std::ios::binary);
	EXPECT_TRUE(f.good()) << "missing fixture " << name;
	std::vector<u8> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	return data;
}

// --- minimal big-endian ELF32 builder for synthetic loader tests ---------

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

// A valid, minimal ELF32/EM_SPU: one PT_LOAD at `vaddr` holding `filesz` bytes
// (from `payload`) mapped with memsz `memsz`, entry `entry`.
std::vector<u8> build_elf(u32 entry, u32 vaddr, u32 filesz, u32 memsz,
                          const std::vector<u8>& payload, u16 machine = 23, u16 etype = 2)
{
	std::vector<u8> v;
	v.resize(52 + 32 + filesz);
	if (payload.size() < filesz)
	{
		return {};
	}

	// ELF header (52 bytes).
	v[0] = 0x7f; v[1] = 'E'; v[2] = 'L'; v[3] = 'F';
	v[4] = 1; // ELFCLASS32
	v[5] = 2; // big-endian
	v[6] = 1; // EV_CURRENT
	put_u16(v, 16, etype);
	put_u16(v, 18, machine);
	put_u32(v, 20, 1); // e_version
	put_u32(v, 24, entry);
	put_u32(v, 28, 52); // e_phoff
	put_u32(v, 36, 0);  // e_flags
	put_u16(v, 40, 52); // e_ehsize
	put_u16(v, 42, 32); // e_phentsize
	put_u16(v, 44, 1);  // e_phnum

	// Program header at offset 52.
	const std::size_t ph = 52;
	put_u32(v, ph + 0, 1);   // PT_LOAD
	put_u32(v, ph + 4, 52 + 32);
	put_u32(v, ph + 8, vaddr);
	put_u32(v, ph + 12, vaddr);
	put_u32(v, ph + 16, filesz);
	put_u32(v, ph + 20, memsz);
	put_u32(v, ph + 24, 5);  // R+X
	put_u32(v, ph + 28, 0x80);

	// Payload.
	for (u32 i = 0; i < filesz; i++)
	{
		v[52 + 32 + i] = payload[i];
	}
	return v;
}

} // namespace

// ---------------------------------------------------------------------------
// Real fixtures
// ---------------------------------------------------------------------------

TEST(SpuElfLoader, LoadsProg1)
{
	const auto elf = read_file("prog1.elf");
	ASSERT_FALSE(elf.empty());
	SpuState st;

	const SpuLoadResult r = spu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.entry, 0u);
	EXPECT_EQ(r.loaded_segments, 1u); // PT_NOTE is not mappable
	EXPECT_EQ(r.loaded_bytes, 0x20u);
	EXPECT_EQ(st.pc, 0u);

	// Code bytes must land in the local store exactly as in the file segment.
	for (u32 i = 0; i < 0x20; i++)
	{
		EXPECT_EQ(st.ls.data[0x00 + i], elf[128 + i]) << "byte " << i;
	}
	EXPECT_EQ(st.ls.read_word(0x00), 0x40911104u);
}

TEST(SpuElfLoader, LoadsProg2EntryAndContent)
{
	const auto elf = read_file("prog2.elf");
	ASSERT_FALSE(elf.empty());
	SpuState st;

	const SpuLoadResult r = spu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.entry, 0xD0u);
	EXPECT_EQ(r.loaded_segments, 1u);
	EXPECT_EQ(r.loaded_bytes, 0x160u);
	EXPECT_EQ(st.pc, 0xD0u);
	EXPECT_EQ(st.ls.read_word(0xD0), 0x24004080u);
}

// ---------------------------------------------------------------------------
// Running the fixtures end to end
// ---------------------------------------------------------------------------

TEST(SpuElfLoader, RunsProg1ToCompletion)
{
	const auto elf = read_file("prog1.elf");
	ASSERT_FALSE(elf.empty());
	SpuState st;
	ASSERT_TRUE(spu_load_elf(st, elf.data(), elf.size()));

	const SpuRunResult run = spu_run(st, 64);

	EXPECT_TRUE(run.halted);
	EXPECT_FALSE(run.illegal);
	EXPECT_FALSE(run.step_limit);
	EXPECT_EQ(run.signal, 0x210u); // STOP at 0x14
	EXPECT_EQ(run.steps, 6u);

	EXPECT_EQ(st.r[4], VReg::from32r(0x00002222));
	EXPECT_EQ(st.r[5], VReg::from32r(0x00001000));
	EXPECT_EQ(st.r[6], VReg::from32r(0x00002223));

	// STQD r6 @ [r5] -> quad at 0x1000.
	EXPECT_EQ(st.ls.read_quad(0x1000), VReg::from32r(0x00002223));
	// STQA r4 @ 0x40 << 2 -> quad at 0x100.
	EXPECT_EQ(st.ls.read_quad(0x100), VReg::from32r(0x00002222));
}

TEST(SpuElfLoader, RunsProg2Bounded)
{
	// prog2 is a real compiled image (entry 0xD0) whose prologue dereferences the
	// stack pointer $r1. With an uninitialized $r1 == 0 the prologue's STQD
	// clobbers its own code quad at 0x10 with zeros, so execution falls into the
	// zeroed trap words and STOPs immediately. This locks in the deterministic
	// behavior of a fresh state (no OS stack setup) rather than chasing the
	// routine's data-dependent infinite loop.
	const auto elf = read_file("prog2.elf");
	ASSERT_FALSE(elf.empty());
	SpuState st;
	ASSERT_TRUE(spu_load_elf(st, elf.data(), elf.size()));

	const SpuRunResult run = spu_run(st, 100000);

	EXPECT_TRUE(run.halted);
	EXPECT_FALSE(run.illegal);
	EXPECT_FALSE(run.step_limit);
	EXPECT_EQ(run.signal, 0u); // body STOPs on the zero word at 0x10
	EXPECT_EQ(run.steps, 16u);
	EXPECT_EQ(st.pc, 0x10u);
}

// ---------------------------------------------------------------------------
// Synthetic negative / edge cases
// ---------------------------------------------------------------------------

TEST(SpuElfLoader, RejectsBadMagic)
{
	SpuState st;
	st.pc = 0x1234;

	std::vector<u8> bad = build_elf(0, 0, 0x10, 0x10, std::vector<u8>(0x10, 0));
	bad[0] = 0x00; // no 0x7f
	const SpuLoadResult r = spu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("magic"), std::string::npos);
	EXPECT_EQ(st.pc, 0x1234u); // untouched on failure
}

TEST(SpuElfLoader, RejectsWrongMachine)
{
	SpuState st;
	std::vector<u8> bad = build_elf(0, 0, 0x10, 0x10, std::vector<u8>(0x10, 0), 3 /* EM_386 */);
	const SpuLoadResult r = spu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("e_machine"), std::string::npos);
}

TEST(SpuElfLoader, RejectsNonExec)
{
	SpuState st;
	std::vector<u8> bad = build_elf(0, 0, 0x10, 0x10, std::vector<u8>(0x10, 0), 23, 1 /* ET_REL */);
	const SpuLoadResult r = spu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("ET_EXEC"), std::string::npos);
}

TEST(SpuElfLoader, RejectsTruncatedFile)
{
	SpuState st;
	const auto elf = read_file("prog1.elf");
	ASSERT_FALSE(elf.empty());
	// prog1's whole segment lives at file offset 128 (0x20 bytes; EOF is 624).
	// Truncate to 144: the header and program header table still parse, but the
	// segment's tail is cut off.
	const std::vector<u8> truncated(elf.begin(), elf.begin() + 144);
	const SpuLoadResult r = spu_load_elf(st, truncated.data(), truncated.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("file range"), std::string::npos);
}

TEST(SpuElfLoader, RejectsOutOfRangeSegment)
{
	SpuState st;
	// vaddr + memsz beyond the 256 KiB local store.
	std::vector<u8> bad = build_elf(0, 0x40000, 0x10, 0x10, std::vector<u8>(0x10, 0));
	const SpuLoadResult r = spu_load_elf(st, bad.data(), bad.size());
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.error.find("local store"), std::string::npos);
}

TEST(SpuElfLoader, BssTailIsZeroFilled)
{
	// 0x10 code bytes at vaddr 0x20, memsz 0x30: the extra 0x20 bytes (0x30..0x4F)
	// must come out zero.
	std::vector<u8> payload(0x10, 0xAB);
	SpuState st;
	std::vector<u8> elf = build_elf(0x20, 0x20, 0x10, 0x30, payload);
	ASSERT_EQ(elf.size(), 52 + 32 + 0x10);

	const SpuLoadResult r = spu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_EQ(r.loaded_bytes, 0x10u);
	EXPECT_TRUE(st.ls.empty() == false);

	// Code bytes preserved.
	for (u32 i = 0; i < 0x10; i++)
	{
		EXPECT_EQ(st.ls.data[0x20 + i], 0xAB) << "code byte " << i;
	}
	// BSS bytes zeroed.
	for (u32 i = 0x30; i < 0x50; i++)
	{
		EXPECT_EQ(st.ls.data[i], 0u) << "bss byte " << i;
	}
}

TEST(SpuElfLoader, SingleFieldHeaderMutationsAreRejected)
{
	const std::vector<u8> base = build_elf(0, 0, 0x10, 0x10, std::vector<u8>(0x10, 0));
	const auto reject = [](const std::vector<u8>& elf) {
		SpuState st;
		const SpuLoadResult r = spu_load_elf(st, elf.data(), elf.size());
		EXPECT_FALSE(r.ok);
		EXPECT_FALSE(r.error.empty());
	};

	std::vector<u8> elf = base;
	put_u32(elf, 28, 0xffffffffu);
	reject(elf);

	elf = base;
	put_u16(elf, 44, 0xffffu);
	reject(elf);

	elf = base;
	put_u32(elf, 52 + 4, 0xffffffffu);
	reject(elf);

	elf = base;
	put_u32(elf, 52 + 16, 0xffffffffu);
	reject(elf);

	elf = base;
	put_u32(elf, 52 + 20, 0xffffffffu);
	reject(elf);
}