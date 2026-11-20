#include "emulator.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

void be16(std::uint8_t* p, std::uint16_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 8);
	p[1] = static_cast<std::uint8_t>(v);
}

void be32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

void be64(std::uint8_t* p, std::uint64_t v)
{
	for (int i = 7; i >= 0; --i)
	{
		p[i] = static_cast<std::uint8_t>(v);
		v >>= 8;
	}
}

std::vector<std::uint8_t> build_elf(std::uint32_t entry, std::uint32_t vaddr,
                                    const std::vector<std::uint32_t>& words)
{
	std::vector<std::uint8_t> data(120);
	data[0] = 0x7f;
	data[1] = 'E';
	data[2] = 'L';
	data[3] = 'F';
	data[4] = 2;
	data[5] = 2;
	data[6] = 1;
	be16(data.data() + 16, 2);
	be16(data.data() + 18, 21);
	be32(data.data() + 20, 1);
	be64(data.data() + 24, entry);
	be64(data.data() + 32, 64);
	be16(data.data() + 54, 56);
	be16(data.data() + 56, 1);

	std::uint8_t* ph = data.data() + 64;
	const std::uint32_t filesz = static_cast<std::uint32_t>(words.size()) * 4;
	be32(ph + 0, 1);
	be32(ph + 4, 5);
	be64(ph + 8, 120);
	be64(ph + 16, vaddr);
	be64(ph + 24, vaddr);
	be64(ph + 32, filesz);
	be64(ph + 40, filesz);

	const std::size_t pos = data.size();
	data.resize(pos + filesz);
	for (std::size_t i = 0; i < words.size(); ++i)
	{
		be32(data.data() + pos + i * 4, words[i]);
	}
	return data;
}

std::uint32_t op32(std::uint32_t primary, std::uint32_t rt, std::uint32_t ra, std::uint16_t imm)
{
	return (primary << 26) | (rt << 21) | (ra << 16) | imm;
}

bool contains(const std::string& text, const char* needle)
{
	return text.find(needle) != std::string::npos;
}

} // namespace

TEST(MemoryDumpSeam, DefaultLeavesDumpEmpty)
{
	const std::vector<std::uint8_t> elf =
	    build_elf(0x100, 0x100, {op32(24, 3, 0, 0x1234), op32(24, 4, 0, 0x5678)});
	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 2);
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_TRUE(r.memory_dump.empty());
	EXPECT_TRUE(r.ppu_state_dump.empty());
	EXPECT_TRUE(r.spu_state_dump.empty());
}

TEST(MemoryDumpSeam, SyntheticPpuGuestReportsLoadedWords)
{
	const std::vector<std::uint8_t> elf =
	    build_elf(0x100, 0x100, {op32(24, 3, 0, 0x1234), op32(24, 4, 0, 0x5678),
	                             op32(24, 5, 0, 0x9abc), op32(24, 0, 0, 0)});
	const cellforge::BootResult r =
	    cellforge::boot_elf(elf.data(), elf.size(), 4, nullptr, 0, 0, 0x100, 16);
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_FALSE(r.memory_dump.empty());
	EXPECT_TRUE(contains(r.memory_dump, "memory: start=0x00000100 bytes=16 shown=16 lines=1"));
	EXPECT_TRUE(contains(r.memory_dump, "0x00000100 ram"));
	EXPECT_TRUE(contains(r.memory_dump, "60 60 12 34 60 80 56 78 60 a0 9a bc 60 00 00 00"));
	EXPECT_TRUE(contains(r.memory_dump, "0x60601234 0x60805678 0x60a09abc 0x60000000"));
	EXPECT_TRUE(r.ppu_state_dump.empty());
	EXPECT_TRUE(r.spu_state_dump.empty());
}

TEST(MemoryDumpSeam, LocalPpuFixtureReportsRam)
{
	const std::string path = std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf";
	const cellforge::BootResult r = cellforge::boot_image(path, 1, nullptr, 0, 0, 0, 32);
	ASSERT_TRUE(r.ok) << r.error << " path=" << path;
	ASSERT_FALSE(r.memory_dump.empty());
	EXPECT_TRUE(contains(r.memory_dump, "memory: start=0x00000000 bytes=32 shown=32 lines=2"));
	EXPECT_TRUE(contains(r.memory_dump, "0x00000000 ram"));
	EXPECT_TRUE(contains(r.memory_dump, "0x00000010 ram"));
}
