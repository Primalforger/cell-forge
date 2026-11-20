#include "emulator.h"
#include "devices.h"
#include "system_loop.h"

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

using cellforge::ppu::testutil::d_form;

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

TEST(PpuStateDump, SyntheticGuestReportsRegistersAndNextInstructions)
{
    std::vector<std::uint32_t> words = {
        d_form(14, 3, 0, 42),
        d_form(14, 4, 0, 7),
        d_form(24, 0, 5, 0x1234),
    };
    for (int i = 0; i < 8; ++i)
    {
        words.push_back(d_form(24, 0, 0, 0));
    }
    const std::vector<std::uint8_t> elf = build_elf(0x100, 0x100, words);

    cellforge::EmulatedDevices devices;
    const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 3, &devices, 8);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.step_limit);
    EXPECT_FALSE(r.ppu_state_dump.empty());

    EXPECT_TRUE(contains(r.ppu_state_dump, "ppu thread: id="));
    EXPECT_TRUE(contains(r.ppu_state_dump, "nia=0x000000000000010c"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "lr=0x0000000000000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "ctr=0x0000000000000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "cr=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "xer=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "fpscr=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "msr=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "srr0=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "srr1=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "dar=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "dsisr=0x00000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "dec=0x0000000000000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "timebase=0x0000000000000000"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "vrsave=0xffffffff"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "r3=0x000000000000002a"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "r4=0x0000000000000007"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "r5=0x0000000000001234"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "instructions:"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "0x0000010c: 0x60000000 ORI r0,r0,0x0"));
    EXPECT_EQ(count_occurrences(r.ppu_state_dump, " raw=0x60000000"), 8u);
}

TEST(PpuStateDump, LocalGcmSampleReportsActiveThreadInstructions)
{
    const std::string path = std::string(CELLFORGE_GCM_TEST_DATA_DIR) +
                             "/gs_gcm_handle_system_cmd.elf";
    const std::vector<std::uint8_t> elf = read_sample(path);
    ASSERT_FALSE(elf.empty()) << path;

    cellforge::EmulatedDevices devices;
    cellforge::SystemLoop::Config config;
    config.max_frames = 2;
    config.pace = false;
    cellforge::SystemLoop loop(config);
    devices.set_frame_callback([&loop](const cellforge::kernel::GcmFrame& frame) {
        cellforge::FrameView view;
        view.number = frame.number;
        view.width = frame.image_width != 0 ? frame.image_width : frame.width;
        view.height = frame.image_height != 0 ? frame.image_height : frame.height;
        view.guest_ns = frame.guest_ns;
        return loop.on_frame(view);
    });

    const cellforge::BootResult r =
        cellforge::boot_elf(elf.data(), elf.size(), 1ull << 28, &devices, 6);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.stopped);
    EXPECT_TRUE(loop.stop_requested());
    EXPECT_FALSE(r.ppu_state_dump.empty());
    EXPECT_TRUE(contains(r.ppu_state_dump, "ppu thread: id="));
    EXPECT_TRUE(contains(r.ppu_state_dump, "nia=0x"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "gprs:"));
    EXPECT_TRUE(contains(r.ppu_state_dump, "instructions:"));
    EXPECT_EQ(count_occurrences(r.ppu_state_dump, " raw=0x"), 6u);
}
