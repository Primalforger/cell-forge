#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/memory/memory_dump.h"

using namespace cellforge::memory;

namespace {

class FakeSpu final : public MmioDevice
{
public:
	bool read_reg(u32 ea, u32& out) override
	{
		reads.push_back(ea);
		out = 0xdeadbeefu;
		return true;
	}

	bool write_reg(u32 ea, u32 value) override
	{
		writes.push_back(ea);
		return true;
	}

	std::vector<u32> reads;
	std::vector<u32> writes;
};

bool contains(const std::string& text, const char* needle)
{
	return text.find(needle) != std::string::npos;
}

} // namespace

TEST(MemoryDump, RamRowsUseBigEndianWordsAndAscii)
{
	MemorySpace mem;
	for (u32 i = 0; i < 16; ++i)
	{
		mem.raw()[0x100 + i] = static_cast<u8>(0x41u + i);
	}
	const std::string dump = memory_dump(mem, 0x100, 16);
	EXPECT_TRUE(contains(dump, "memory: start=0x00000100 bytes=16 shown=16 lines=1"));
	EXPECT_TRUE(contains(dump, "0x00000100 ram"));
	EXPECT_TRUE(contains(dump, "41 42 43 44 45 46 47 48 49 4a 4b 4c 4d 4e 4f 50"));
	EXPECT_TRUE(contains(dump, "0x41424344 0x45464748 0x494a4b4c 0x4d4e4f50"));
	EXPECT_TRUE(contains(dump, "|ABCDEFGHIJKLMNOP|"));
}

TEST(MemoryDump, RsxLocalMemoryUsesSeparateBacking)
{
	MemorySpace mem;
	mem.local_raw()[0x20] = 0xde;
	mem.local_raw()[0x21] = 0xad;
	mem.local_raw()[0x22] = 0xbe;
	mem.local_raw()[0x23] = 0xef;
	const std::string dump = memory_dump(mem, 0xc0000020u, 4);
	EXPECT_TRUE(contains(dump, "0xc0000020 rsx local memory"));
	EXPECT_TRUE(contains(dump, "de ad be ef"));
	EXPECT_TRUE(contains(dump, "0xdeadbeef"));
}

TEST(MemoryDump, RawSpuLocalStoreIsAnnotated)
{
	MemorySpace mem;
	std::array<u8, kSpuLsSize> store{};
	store[0x10] = 0x12;
	store[0x11] = 0x34;
	store[0x12] = 0x56;
	store[0x13] = 0x78;
	mem.attach_local_store(0, store.data());
	const std::string dump = memory_dump(mem, 0xe0000010u, 4);
	EXPECT_TRUE(contains(dump, "0xe0000010 rawspu0 local store"));
	EXPECT_TRUE(contains(dump, "12 34 56 78"));
	EXPECT_TRUE(contains(dump, "0x12345678"));
	EXPECT_FALSE(contains(dump, "reads=skipped"));
}

TEST(MemoryDump, RegisterRowsDoNotReadDevices)
{
	MemorySpace mem;
	FakeSpu spu;
	mem.attach_mmio(0, &spu);
	const std::string dump = memory_dump(mem, 0xe0040000u, 16);
	EXPECT_TRUE(contains(dump, "0xe0040000 rawspu0 registers"));
	EXPECT_TRUE(contains(dump, "device=attached reads=skipped"));
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

TEST(MemoryDump, GapsAndUnmappedStoresAreAnnotated)
{
	MemorySpace mem;
	const std::string gap = memory_dump(mem, MemorySpace::kRamSize, 4);
	EXPECT_TRUE(contains(gap, "0x10000000 unmapped"));
	EXPECT_TRUE(contains(gap, "?? ?? ?? ??"));

	const std::string local = memory_dump(mem, kRawSpuBase, 4);
	EXPECT_TRUE(contains(local, "0xe0000000 rawspu0 local store (unmapped)"));
	EXPECT_TRUE(contains(local, "????????"));
}

TEST(MemoryDump, CapsRowsAndHandlesTopWrap)
{
	MemorySpace mem;
	const std::string dump = memory_dump(mem, 0xfffffff0u, 64, 4);
	EXPECT_TRUE(contains(dump, "memory: start=0xfffffff0 bytes=64 shown=16 lines=1"));
	EXPECT_TRUE(contains(dump, "0xfffffff0 rawspu511 (unsupported slot)"));
	EXPECT_TRUE(contains(dump, "... truncated (shown=16 of 64 bytes) ..."));
	EXPECT_FALSE(contains(dump, "0x00000000"));

	const std::string capped = memory_dump(mem, 0, 64, 2);
	EXPECT_TRUE(contains(capped, "bytes=64 shown=32 lines=2"));
	EXPECT_TRUE(contains(capped, "0x00000010 ram"));
	EXPECT_FALSE(contains(capped, "0x00000020"));
}
