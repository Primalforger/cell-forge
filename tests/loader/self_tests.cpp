#include "self.h"

#include "aes.h"

#include "../../src/emulator/emulator.h"

#include <gtest/gtest.h>
#include <zlib.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kMetadataOffset = 0x200;
constexpr std::size_t kMetadataInfoOffset = kMetadataOffset + 0x20;
constexpr std::size_t kMetadataHeadersOffset = kMetadataInfoOffset + 0x40;
constexpr std::size_t kHeaderSize = 0x320;
constexpr std::size_t kSegment0Offset = 0x400;
constexpr std::size_t kSegment1Offset = 0x480;
constexpr std::size_t kSegment0Size = 16;
constexpr std::size_t kSegment1Size = 64;

void put_be16(std::uint8_t* p, std::uint16_t value)
{
    p[0] = static_cast<std::uint8_t>(value >> 8);
    p[1] = static_cast<std::uint8_t>(value);
}

void put_be32(std::uint8_t* p, std::uint32_t value)
{
    p[0] = static_cast<std::uint8_t>(value >> 24);
    p[1] = static_cast<std::uint8_t>(value >> 16);
    p[2] = static_cast<std::uint8_t>(value >> 8);
    p[3] = static_cast<std::uint8_t>(value);
}

void put_be64(std::uint8_t* p, std::uint64_t value)
{
    for (int i = 0; i < 8; i++)
    {
        p[i] = static_cast<std::uint8_t>(value >> (56 - i * 8));
    }
}

std::vector<std::uint8_t> compress_zlib(const std::vector<std::uint8_t>& data)
{
    uLongf size = compressBound(static_cast<uLong>(data.size()));
    std::vector<std::uint8_t> compressed(static_cast<std::size_t>(size));
    const int status = compress2(compressed.data(), &size, data.data(),
                                 static_cast<uLong>(data.size()), 9);
    EXPECT_EQ(status, Z_OK);
    compressed.resize(static_cast<std::size_t>(size));
    return compressed;
}

void write_program_header(std::uint8_t* p, std::uint64_t offset, std::uint64_t vaddr,
                          std::uint64_t size)
{
    put_be32(p, 1);
    put_be32(p + 4, 5);
    put_be64(p + 8, offset);
    put_be64(p + 16, vaddr);
    put_be64(p + 24, 0);
    put_be64(p + 32, size);
    put_be64(p + 40, size);
    put_be64(p + 48, 0x1000);
}

struct BuiltSelf
{
    std::vector<std::uint8_t> image;
    std::vector<std::uint8_t> segment0;
    std::vector<std::uint8_t> segment1;
    cellforge::loader::SelfAppKey app_key;
};

BuiltSelf build_self(bool debug = false, bool npdrm = false)
{
    BuiltSelf built;
    built.segment0.resize(kSegment0Size);
    built.segment1.resize(kSegment1Size);
    for (std::size_t i = 0; i < built.segment0.size(); i++)
    {
        built.segment0[i] = static_cast<std::uint8_t>(0x40 + i);
    }
    for (std::size_t i = 0; i < built.segment1.size(); i++)
    {
        built.segment1[i] = static_cast<std::uint8_t>(0x80 + i);
    }

    const std::vector<std::uint8_t> compressed = compress_zlib(built.segment1);
    const std::size_t total_size = kSegment1Offset + compressed.size();
    built.image.assign(total_size, 0);

    std::uint8_t* header = built.image.data();
    put_be32(header, 0x53434500);
    put_be16(header + 4, 2);
    put_be16(header + 8, static_cast<std::uint16_t>((debug ? 0x8000 : 0) | 0x1c));
    put_be16(header + 10, 1);
    put_be32(header + 12, static_cast<std::uint32_t>(kMetadataOffset));
    put_be64(header + 16, kHeaderSize);
    put_be64(header + 24, total_size);

    std::uint8_t* ext = header + 0x20;
    put_be64(ext + 8, 0x70);
    put_be64(ext + 16, 0x90);
    put_be64(ext + 24, 0xd0);
    put_be64(ext + 32, 0x140);
    if (npdrm)
    {
        put_be64(ext + 56, 0x180);
        put_be64(ext + 64, 0x10);
        put_be32(header + 0x180, 3);
        put_be32(header + 0x184, 0x10);
    }

    std::uint8_t* program = header + 0x70;
    put_be32(program + 12, 4);
    put_be64(program + 16, 0x0001000000000000ull);

    std::uint8_t* elf_header = header + 0x90;
    elf_header[0] = 0x7f;
    elf_header[1] = 'E';
    elf_header[2] = 'L';
    elf_header[3] = 'F';
    elf_header[4] = 2;
    elf_header[5] = 2;
    elf_header[6] = 1;
    put_be16(elf_header + 16, 2);
    put_be16(elf_header + 18, 0x15);
    put_be32(elf_header + 20, 1);
    put_be64(elf_header + 24, 0x1000);
    put_be64(elf_header + 32, 0x40);
    put_be64(elf_header + 40, 0x140);
    put_be16(elf_header + 52, 0x40);
    put_be16(elf_header + 54, 0x38);
    put_be16(elf_header + 56, 2);
    put_be16(elf_header + 58, 0x40);
    put_be16(elf_header + 60, 1);
    put_be16(elf_header + 62, 0);

    write_program_header(header + 0xd0, kSegment0Offset, 0x1000, kSegment0Size);
    write_program_header(header + 0xd0 + 0x38, kSegment1Offset, 0x2000, kSegment1Size);

    std::uint8_t* section_header = header + 0x140;
    put_be32(section_header + 4, 1);
    put_be64(section_header + 24, kSegment0Offset);
    put_be64(section_header + 32, kSegment0Size);

    std::array<std::uint8_t, 16> metadata_key{};
    std::array<std::uint8_t, 16> metadata_iv{};
    for (std::size_t i = 0; i < metadata_key.size(); i++)
    {
        metadata_key[i] = static_cast<std::uint8_t>(0x30 + i);
        metadata_iv[i] = static_cast<std::uint8_t>(0x50 + i);
    }

    std::array<std::uint8_t, 0x40> metadata_info{};
    std::memcpy(metadata_info.data(), metadata_key.data(), metadata_key.size());
    std::memcpy(metadata_info.data() + 32, metadata_iv.data(), metadata_iv.size());

    if (!debug)
    {
        for (std::size_t i = 0; i < built.app_key.erk.size(); i++)
        {
            built.app_key.erk[i] = static_cast<std::uint8_t>(0x10 + i);
        }
        for (std::size_t i = 0; i < built.app_key.riv.size(); i++)
        {
            built.app_key.riv[i] = static_cast<std::uint8_t>(0x60 + i);
        }
        built.app_key.revision = 0x1c;
        cellforge::loader::Aes metadata_aes(built.app_key.erk);
        cellforge::loader::aes_cbc_encrypt(metadata_aes, built.app_key.riv.data(),
                                           metadata_info.data(), metadata_info.data(),
                                           metadata_info.size());
    }
    std::memcpy(header + kMetadataInfoOffset, metadata_info.data(), metadata_info.size());

    std::vector<std::uint8_t> metadata_headers(0xc0, 0);
    put_be32(metadata_headers.data() + 12, 2);
    put_be32(metadata_headers.data() + 16, 4);
    std::uint8_t* section0 = metadata_headers.data() + 0x20;
    put_be64(section0, kSegment0Offset);
    put_be64(section0 + 8, kSegment0Size);
    put_be32(section0 + 16, 2);
    put_be32(section0 + 20, 0);
    put_be32(section0 + 32, 3);
    put_be32(section0 + 36, 0);
    put_be32(section0 + 40, 1);
    put_be32(section0 + 44, 0);

    std::uint8_t* section1 = metadata_headers.data() + 0x50;
    put_be64(section1, kSegment1Offset);
    put_be64(section1 + 8, compressed.size());
    put_be32(section1 + 16, 2);
    put_be32(section1 + 20, 1);
    put_be32(section1 + 32, 3);
    put_be32(section1 + 36, 2);
    put_be32(section1 + 40, 3);
    put_be32(section1 + 44, 2);

    std::vector<std::array<std::uint8_t, 16>> keys(4);
    for (std::size_t k = 0; k < keys.size(); k++)
    {
        for (std::size_t i = 0; i < keys[k].size(); i++)
        {
            keys[k][i] = static_cast<std::uint8_t>(0x80 + k * 0x10 + i);
        }
    }
    for (std::size_t k = 0; k < keys.size(); k++)
    {
        std::memcpy(metadata_headers.data() + 0x80 + k * 16, keys[k].data(), 16);
    }

    cellforge::loader::Aes metadata_header_aes(metadata_key);
    cellforge::loader::aes_ctr_crypt(metadata_header_aes, metadata_iv.data(),
                                     metadata_headers.data(), header + kMetadataHeadersOffset,
                                     metadata_headers.size());

    cellforge::loader::Aes segment0_aes(keys[0]);
    cellforge::loader::aes_ctr_crypt(segment0_aes, keys[1].data(), built.segment0.data(),
                                     header + kSegment0Offset, built.segment0.size());
    cellforge::loader::Aes segment1_aes(keys[2]);
    cellforge::loader::aes_ctr_crypt(segment1_aes, keys[3].data(), compressed.data(),
                                     header + kSegment1Offset, compressed.size());

    return built;
}

} // namespace

TEST(Self, DetectsMagic)
{
    const BuiltSelf built = build_self();
    EXPECT_TRUE(cellforge::loader::is_self_image(built.image.data(), built.image.size()));
    EXPECT_FALSE(cellforge::loader::is_self_image(built.image.data(), 3));
}

TEST(Self, DecryptsAndDecompressesSyntheticImage)
{
    BuiltSelf built = build_self();
    const cellforge::loader::SelfAppKey key = built.app_key;
    const auto result = cellforge::loader::decrypt_self(
        built.image.data(), built.image.size(), std::span<const cellforge::loader::SelfAppKey>(&key, 1));

    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.was_self);
    EXPECT_EQ(result.program_type, 4u);
    EXPECT_EQ(result.revision, 0x1cu);
    EXPECT_EQ(result.program_version, 0x0001000000000000ull);
    EXPECT_EQ(result.decrypted_sections, 2u);
    EXPECT_EQ(result.decompressed_sections, 1u);
    EXPECT_EQ(result.elf.size(), kSegment1Offset + kSegment1Size);
    EXPECT_EQ(result.elf[0], 0x7f);
    EXPECT_EQ(result.elf[1], 'E');
    EXPECT_EQ(std::vector<std::uint8_t>(result.elf.begin() + kSegment0Offset,
                                        result.elf.begin() + kSegment0Offset + kSegment0Size),
              built.segment0);
    EXPECT_EQ(std::vector<std::uint8_t>(result.elf.begin() + kSegment1Offset,
                                        result.elf.begin() + kSegment1Offset + kSegment1Size),
              built.segment1);
}

TEST(Self, DecryptsDebugImageWithoutKey)
{
    BuiltSelf built = build_self(true);
    const auto result =
        cellforge::loader::decrypt_self(built.image.data(), built.image.size(), {});
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(std::vector<std::uint8_t>(result.elf.begin() + kSegment0Offset,
                                        result.elf.begin() + kSegment0Offset + kSegment0Size),
              built.segment0);
}

TEST(Self, BootImageDecryptsADebugSelfFile)
{
    BuiltSelf built = build_self(true);
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "cellforge_boot_image_self.bin";
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(built.image.data()),
                   static_cast<std::streamsize>(built.image.size()));
    }
    const cellforge::BootResult result = cellforge::boot_image(path.string(), 16);
    std::error_code error;
    std::filesystem::remove(path, error);

    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.was_self);
    EXPECT_FALSE(result.was_iso);
    EXPECT_TRUE(result.loaded);
    EXPECT_EQ(result.machine, 21u);
    EXPECT_EQ(result.loaded_segments, 2u);
    EXPECT_EQ(result.self_revision, 0x801cu);
}

TEST(Self, RejectsUnknownKeyRevision)
{
    BuiltSelf built = build_self();
    cellforge::loader::SelfAppKey key = built.app_key;
    key.revision = 0x1d;
    const auto result = cellforge::loader::decrypt_self(
        built.image.data(), built.image.size(), std::span<const cellforge::loader::SelfAppKey>(&key, 1));
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("key"), std::string::npos);
}

TEST(Self, RejectsNpdrmImage)
{
    BuiltSelf built = build_self(false, true);
    const cellforge::loader::SelfAppKey key = built.app_key;
    const auto result = cellforge::loader::decrypt_self(
        built.image.data(), built.image.size(), std::span<const cellforge::loader::SelfAppKey>(&key, 1));
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("NPDRM"), std::string::npos);
}

TEST(Self, RejectsUnsupportedProgramType)
{
    BuiltSelf built = build_self();
    put_be32(built.image.data() + 0x70 + 12, 5);
    const cellforge::loader::SelfAppKey key = built.app_key;
    const auto result = cellforge::loader::decrypt_self(
        built.image.data(), built.image.size(), std::span<const cellforge::loader::SelfAppKey>(&key, 1));
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("program type"), std::string::npos);
}

TEST(Self, RejectsTruncatedImage)
{
    BuiltSelf built = build_self();
    const auto result = cellforge::loader::decrypt_self(built.image.data(), 0x100, {});
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
}

TEST(Self, RejectsNonSelfImage)
{
    const std::array<std::uint8_t, 4> image{0x7f, 'E', 'L', 'F'};
    const auto result = cellforge::loader::decrypt_self(image.data(), image.size(), {});
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.was_self);
}
