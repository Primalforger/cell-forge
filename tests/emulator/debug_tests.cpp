#include "emulator.h"
#include "devices.h"

#include "../ppu/test_helpers.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

namespace {

void put32(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >> 8);
    p[3] = static_cast<std::uint8_t>(v);
}

void be16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>(v >> 8);
    p[1] = static_cast<std::uint8_t>(v);
}

void be32(std::uint8_t* p, std::uint32_t v)
{
    put32(p, v);
}

void be64(std::uint8_t* p, std::uint64_t v)
{
    for (int i = 7; i >= 0; --i)
    {
        p[i] = static_cast<std::uint8_t>(v);
        v >>= 8;
    }
}

std::uint32_t rdu32(const std::uint8_t* p)
{
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
           (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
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
    std::size_t offset = 0;
    for (std::uint32_t word : words)
    {
        be32(data.data() + pos + offset, word);
        offset += 4;
    }
    return data;
}

std::vector<std::uint8_t> read_sample(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

bool contains(const std::string& text, const char* needle)
{
    return text.find(needle) != std::string::npos;
}

}

TEST(DebugBoot, PpuBreakpointStopsBeforeMatchingInstruction)
{
    using cellforge::ppu::testutil::d_form;
    const std::vector<std::uint32_t> words = {
        d_form(14, 3, 0, 1),
        d_form(14, 3, 0, 2),
        d_form(14, 4, 0, 3),
    };
    const std::vector<std::uint8_t> elf = build_elf(0x100, 0x100, words);
    cellforge::DebugOptions debug;
    debug.ppu_breakpoints.push_back(0x104);

    const cellforge::BootResult r =
        cellforge::boot_elf(elf.data(), elf.size(), 32, nullptr, 0, 0, 0, 0, debug);

    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.debug_breakpoint_hit);
    EXPECT_FALSE(r.debug_breakpoint_is_spu);
    EXPECT_EQ(r.debug_breakpoint_pc, 0x104u);
    EXPECT_EQ(r.debug_breakpoint_word, words[1]);
    EXPECT_EQ(r.debug_breakpoint_thread, 0u);
    EXPECT_EQ(r.steps, 1u);
    EXPECT_FALSE(r.exited);
    EXPECT_FALSE(r.illegal);
    EXPECT_FALSE(r.step_limit);
}

TEST(DebugBoot, WatchpointReportsGuestStore)
{
    using cellforge::ppu::testutil::d_form;
    const std::vector<std::uint32_t> words = {
        d_form(15, 3, 0, 0x1122),
        d_form(24, 3, 3, 0x3344),
        d_form(15, 4, 0, 0x0000),
        d_form(24, 4, 4, 0x2000),
        d_form(36, 3, 4, 0),
        d_form(14, 11, 0, 0),
        17u << 26,
    };
    const std::vector<std::uint8_t> elf = build_elf(0x100, 0x100, words);
    cellforge::DebugOptions debug;
    debug.watch_ea = 0x2000;
    debug.watch_bytes = 4;

    const cellforge::BootResult r =
        cellforge::boot_elf(elf.data(), elf.size(), 32, nullptr, 0, 0, 0, 0, debug);

    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.debug_watchpoint_hit);
    EXPECT_FALSE(r.debug_breakpoint_hit);
    EXPECT_EQ(r.debug_watchpoint_ea, 0x2000u);
    EXPECT_EQ(r.debug_watchpoint_before, 0u);
    EXPECT_EQ(r.debug_watchpoint_after, 0x11223344u);
    EXPECT_EQ(r.debug_watchpoint_pc, 0x110u);
    EXPECT_EQ(r.debug_watchpoint_thread, 0u);
    EXPECT_EQ(r.steps, 5u);
    EXPECT_FALSE(r.exited);
    EXPECT_FALSE(r.illegal);
    EXPECT_FALSE(r.step_limit);
}

TEST(DebugBoot, ThreadDumpReportsLocalImageThreads)
{
    const std::string path = std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf";
    const std::vector<std::uint8_t> elf = read_sample(path);
    ASSERT_FALSE(elf.empty()) << path;
    cellforge::DebugOptions debug;
    debug.dump_threads = true;

    const cellforge::BootResult r =
        cellforge::boot_elf(elf.data(), elf.size(), 6, nullptr, 0, 0, 0, 0, debug);

    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.thread_dump.empty());
    EXPECT_TRUE(contains(r.thread_dump, "threads: total=1"));
    EXPECT_TRUE(contains(r.thread_dump, "ppu 0: id=0"));
    EXPECT_TRUE(contains(r.thread_dump, "spus: total=0"));
}

TEST(DebugBoot, SpuBreakpointStopsDirectImage)
{
    const std::string path = std::string(CELLFORGE_TEST_DATA_DIR) + "/prog1.elf";
    const std::vector<std::uint8_t> elf = read_sample(path);
    ASSERT_FALSE(elf.empty()) << path;
    ASSERT_GE(elf.size(), 28u);
    const std::uint32_t entry = rdu32(elf.data() + 24);
    cellforge::DebugOptions debug;
    debug.spu_breakpoints.push_back(entry);

    const cellforge::BootResult r =
        cellforge::boot_elf(elf.data(), elf.size(), 64, nullptr, 0, 0, 0, 0, debug);

    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.debug_breakpoint_hit);
    EXPECT_TRUE(r.debug_breakpoint_is_spu);
    EXPECT_EQ(r.debug_breakpoint_pc, entry);
    EXPECT_EQ(r.steps, 0u);
    EXPECT_FALSE(r.illegal);
    EXPECT_FALSE(r.step_limit);
}
