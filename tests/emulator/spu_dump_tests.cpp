#include "emulator.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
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

std::vector<std::uint8_t> build_spu_elf(std::uint32_t entry, std::uint32_t vaddr,
                                        const std::vector<std::uint32_t>& words)
{
	std::vector<std::uint8_t> data(84);
	data[0] = 0x7f;
	data[1] = 'E';
	data[2] = 'L';
	data[3] = 'F';
	data[4] = 1;
	data[5] = 2;
	data[6] = 1;
	be16(data.data() + 16, 2);
	be16(data.data() + 18, 23);
	be32(data.data() + 20, 1);
	be32(data.data() + 24, entry);
	be32(data.data() + 28, 52);
	be16(data.data() + 40, 52);
	be16(data.data() + 42, 32);
	be16(data.data() + 44, 1);

	std::uint8_t* ph = data.data() + 52;
	const std::uint32_t filesz = static_cast<std::uint32_t>(words.size()) * 4;
	be32(ph + 0, 1);
	be32(ph + 4, 84);
	be32(ph + 8, vaddr);
	be32(ph + 12, vaddr);
	be32(ph + 16, filesz);
	be32(ph + 20, filesz);
	be32(ph + 24, 5);
	be32(ph + 28, 0x80);

	const std::size_t pos = data.size();
	data.resize(pos + filesz);
	for (std::size_t i = 0; i < words.size(); ++i)
	{
		be32(data.data() + pos + i * 4, words[i]);
	}
	return data;
}

bool contains(const std::string& text, const char* needle)
{
	return text.find(needle) != std::string::npos;
}

std::size_t count_occurrences(const std::string& text, const char* needle)
{
	const std::string value(needle);
	std::size_t count = 0;
	std::size_t pos = 0;
	while ((pos = text.find(value, pos)) != std::string::npos)
	{
		++count;
		pos += value.size();
	}
	return count;
}

std::vector<std::uint8_t> read_sample(const std::string& path)
{
	std::ifstream f(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

}

TEST(SpuStateDump, SyntheticGuestReportsRegistersAndNextInstructions)
{
	const std::vector<std::uint8_t> elf = build_spu_elf(
	    0x100, 0x100, {0x40911104u, 0x40880005u, 0x409f8001u, 0x00000210u});

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 8, nullptr, 0, 4);
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.steps, 4u);
	EXPECT_EQ(r.cpu_signal, 0x210u);
	ASSERT_FALSE(r.spu_state_dump.empty());
	EXPECT_TRUE(r.ppu_state_dump.empty());

	EXPECT_TRUE(contains(r.spu_state_dump, "spu thread: direct image"));
	EXPECT_TRUE(contains(r.spu_state_dump, "halted=1 illegal=0"));
	EXPECT_TRUE(contains(r.spu_state_dump, "pc=0x00000110"));
	EXPECT_TRUE(contains(r.spu_state_dump, "sp=0x00003f00"));
	EXPECT_TRUE(contains(r.spu_state_dump, "signal=0x00000210"));
	EXPECT_TRUE(contains(r.spu_state_dump, "r4=0x00002222/0x00002222/0x00002222/0x00002222"));
	EXPECT_TRUE(contains(r.spu_state_dump, "r5=0x00001000/0x00001000/0x00001000/0x00001000"));
	EXPECT_TRUE(contains(r.spu_state_dump, "local store: bytes=262144"));
	EXPECT_TRUE(contains(r.spu_state_dump, "channels:"));
	EXPECT_TRUE(contains(r.spu_state_dump, "dma queues:"));
	EXPECT_TRUE(contains(r.spu_state_dump, "instructions:"));
	EXPECT_TRUE(contains(r.spu_state_dump, "0x00000110: 0x00000000 STOP signal=0x0000 raw=0x00000000"));
	EXPECT_EQ(count_occurrences(r.spu_state_dump, " raw=0x"), 4u);
}

TEST(SpuStateDump, LocalSpuFixtureReportsActiveState)
{
	const std::string path = std::string(CELLFORGE_TEST_DATA_DIR) + "/prog1.elf";
	const std::vector<std::uint8_t> elf = read_sample(path);
	ASSERT_FALSE(elf.empty()) << path;

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 64, nullptr, 0, 5);
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.cpu_signal, 0x210u);
	EXPECT_EQ(r.steps, 6u);
	ASSERT_FALSE(r.spu_state_dump.empty());
	EXPECT_TRUE(contains(r.spu_state_dump, "spu thread: direct image"));
	EXPECT_TRUE(contains(r.spu_state_dump, "pc=0x00000018"));
	EXPECT_TRUE(contains(r.spu_state_dump, "r4=0x00002222/0x00002222/0x00002222/0x00002222"));
	EXPECT_TRUE(contains(r.spu_state_dump, "r5=0x00001000/0x00001000/0x00001000/0x00001000"));
	EXPECT_TRUE(contains(r.spu_state_dump, "r6=0x00002223/0x00002223/0x00002223/0x00002223"));
	EXPECT_TRUE(contains(r.spu_state_dump, "local store: bytes=262144"));
	EXPECT_TRUE(contains(r.spu_state_dump, "channels:"));
	EXPECT_TRUE(contains(r.spu_state_dump, "dma queues:"));
	EXPECT_TRUE(contains(r.spu_state_dump, "instructions:"));
	EXPECT_TRUE(contains(r.spu_state_dump, "STOP signal=0x0000"));
	EXPECT_EQ(count_occurrences(r.spu_state_dump, " raw=0x"), 5u);
}
