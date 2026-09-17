#include "emulator.h"

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <vector>

TEST(Emulator, VersionNonEmpty) {
    EXPECT_FALSE(cellforge::version().empty());
}

TEST(Emulator, VersionIsSemver) {
    EXPECT_EQ(cellforge::version(), "0.1.0");
}

TEST(Emulator, LoggingInitializes) {
    EXPECT_NO_THROW(cellforge::init_logging());
}

namespace {

std::vector<std::uint8_t> read_fixture(const std::string& name)
{
	std::ifstream f(name, std::ios::binary);
	std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	return data;
}

} // namespace

TEST(Emulator, BootsHomebrewPpuToSyscall)
{
	const auto elf = read_fixture(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf");
	ASSERT_FALSE(elf.empty());

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size());
	ASSERT_TRUE(r.ok) << r.error;
	ASSERT_TRUE(r.loaded);
	EXPECT_EQ(r.machine, 21u); // EM_PPC64
	EXPECT_EQ(r.entry, 0x100u);
	EXPECT_EQ(r.loaded_segments, 1u);
	EXPECT_EQ(r.loaded_bytes, 20u);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.step_limit);
	EXPECT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 42); // 6 * 7 via sys_process_exit
	EXPECT_FALSE(r.syscall_unhandled);
	EXPECT_EQ(r.cpu_signal, 3u); // sys_process_exit id from r11
	EXPECT_EQ(r.steps, 5u);
}

TEST(Emulator, BootingGarbageFails)
{
	const std::uint8_t junk[] = {0xde, 0xad, 0xbe, 0xef};
	const cellforge::BootResult r = cellforge::boot_elf(junk, sizeof(junk));
	EXPECT_FALSE(r.ok);
	EXPECT_FALSE(r.loaded);
	EXPECT_FALSE(r.error.empty());
}