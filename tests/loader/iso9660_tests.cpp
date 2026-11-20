#include "iso9660.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kSector = 2048;

void put_le32(std::uint8_t* p, std::uint32_t value)
{
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8);
    p[2] = static_cast<std::uint8_t>(value >> 16);
    p[3] = static_cast<std::uint8_t>(value >> 24);
}

void put_be32(std::uint8_t* p, std::uint32_t value)
{
    p[0] = static_cast<std::uint8_t>(value >> 24);
    p[1] = static_cast<std::uint8_t>(value >> 16);
    p[2] = static_cast<std::uint8_t>(value >> 8);
    p[3] = static_cast<std::uint8_t>(value);
}

void put_both32(std::uint8_t* p, std::uint32_t value)
{
    put_le32(p, value);
    put_be32(p + 4, value);
}

void put_le16(std::uint8_t* p, std::uint16_t value)
{
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8);
}

void put_be16(std::uint8_t* p, std::uint16_t value)
{
    p[0] = static_cast<std::uint8_t>(value >> 8);
    p[1] = static_cast<std::uint8_t>(value);
}

std::size_t write_record(std::uint8_t* directory, std::size_t offset, std::uint32_t extent,
                         std::uint32_t size, bool is_directory, const std::string& name)
{
    std::size_t length = 33 + name.size();
    if ((length & 1) != 0)
    {
        length++;
    }
    directory[offset] = static_cast<std::uint8_t>(length);
    directory[offset + 1] = 0;
    put_both32(directory + offset + 2, extent);
    put_both32(directory + offset + 10, size);
    directory[offset + 25] = is_directory ? 2 : 0;
    directory[offset + 26] = 0;
    directory[offset + 27] = 0;
    put_le16(directory + offset + 28, 1);
    put_be16(directory + offset + 30, 1);
    directory[offset + 32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(directory + offset + 33, name.data(), name.size());
    return offset + length;
}

std::vector<std::uint8_t> build_iso(const std::vector<std::uint8_t>& file_data)
{
    constexpr std::uint32_t root_sector = 20;
    constexpr std::uint32_t game_sector = 21;
    constexpr std::uint32_t user_sector = 22;
    constexpr std::uint32_t file_sector = 23;
    constexpr std::uint32_t sector_count = 24;

    std::vector<std::uint8_t> image(static_cast<std::size_t>(sector_count) * kSector, 0);

    std::uint8_t* pvd = image.data() + 16 * kSector;
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 1;
    put_both32(pvd + 80, sector_count);
    put_le16(pvd + 128, static_cast<std::uint16_t>(kSector));
    put_be16(pvd + 130, static_cast<std::uint16_t>(kSector));
    write_record(pvd, 156, root_sector, kSector, true, std::string(1, '\0'));

    std::uint8_t* terminator = image.data() + 17 * kSector;
    terminator[0] = 255;
    std::memcpy(terminator + 1, "CD001", 5);
    terminator[6] = 1;

    std::uint8_t* root = image.data() + root_sector * kSector;
    std::size_t root_offset = 0;
    root_offset = write_record(root, root_offset, root_sector, kSector, true, std::string(1, '\0'));
    root_offset = write_record(root, root_offset, root_sector, kSector, true, std::string(1, '\1'));
    write_record(root, root_offset, game_sector, kSector, true, "PS3_GAME");

    std::uint8_t* game = image.data() + game_sector * kSector;
    std::size_t game_offset = 0;
    game_offset = write_record(game, game_offset, game_sector, kSector, true, std::string(1, '\0'));
    game_offset = write_record(game, game_offset, game_sector, kSector, true, std::string(1, '\1'));
    write_record(game, game_offset, user_sector, kSector, true, "USRDIR");

    std::uint8_t* user = image.data() + user_sector * kSector;
    std::size_t user_offset = 0;
    user_offset = write_record(user, user_offset, user_sector, kSector, true, std::string(1, '\0'));
    user_offset = write_record(user, user_offset, user_sector, kSector, true, std::string(1, '\1'));
    write_record(user, user_offset, file_sector, static_cast<std::uint32_t>(file_data.size()), false,
                 "EBOOT.BIN;1");

    std::memcpy(image.data() + file_sector * kSector, file_data.data(), file_data.size());
    return image;
}

class TempIso
{
public:
    explicit TempIso(const std::vector<std::uint8_t>& image)
    {
        static int counter = 0;
        path_ = std::filesystem::temp_directory_path() /
                ("cellforge_iso_" + std::to_string(++counter) + ".iso");
        std::ofstream file(path_, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(image.data()),
                   static_cast<std::streamsize>(image.size()));
    }

    ~TempIso()
    {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

} // namespace

TEST(Iso9660, ReadsNestedFile)
{
    const std::vector<std::uint8_t> expected{'E', 'B', 'O', 'O', 'T', 0, 1, 2, 3};
    TempIso image(build_iso(expected));
    cellforge::loader::IsoImage iso;
    std::string error;
    ASSERT_TRUE(iso.open(image.path().string(), error)) << error;

    std::vector<std::uint8_t> actual;
    ASSERT_TRUE(iso.read_file("PS3_GAME/USRDIR/EBOOT.BIN", actual, error)) << error;
    EXPECT_EQ(actual, expected);
}

TEST(Iso9660, MatchesNamesCaseInsensitively)
{
    const std::vector<std::uint8_t> expected{9, 8, 7};
    TempIso image(build_iso(expected));
    cellforge::loader::IsoImage iso;
    std::string error;
    ASSERT_TRUE(iso.open(image.path().string(), error)) << error;

    std::vector<std::uint8_t> actual;
    ASSERT_TRUE(iso.read_file("ps3_game\\USRDIR\\eboot.bin;1", actual, error)) << error;
    EXPECT_EQ(actual, expected);
}

TEST(Iso9660, FindsDirectoryEntry)
{
    TempIso image(build_iso({1, 2, 3}));
    cellforge::loader::IsoImage iso;
    std::string error;
    ASSERT_TRUE(iso.open(image.path().string(), error)) << error;

    cellforge::loader::IsoEntry entry;
    ASSERT_TRUE(iso.find("PS3_GAME/USRDIR", entry, error)) << error;
    EXPECT_TRUE(entry.directory);
    EXPECT_EQ(entry.size, kSector);
}

TEST(Iso9660, ListsNestedEntries)
{
    TempIso image(build_iso({1, 2, 3}));
    cellforge::loader::IsoImage iso;
    std::string error;
    ASSERT_TRUE(iso.open(image.path().string(), error)) << error;

    std::vector<cellforge::loader::IsoListedEntry> entries;
    ASSERT_TRUE(iso.list_entries(entries, error)) << error;
    ASSERT_EQ(entries.size(), 3u);
    EXPECT_EQ(entries[0].path, "PS3_GAME");
    EXPECT_TRUE(entries[0].directory);
    EXPECT_EQ(entries[1].path, "PS3_GAME/USRDIR");
    EXPECT_TRUE(entries[1].directory);
    EXPECT_EQ(entries[2].path, "PS3_GAME/USRDIR/EBOOT.BIN");
    EXPECT_FALSE(entries[2].directory);
    EXPECT_EQ(entries[2].size, 3u);
}

TEST(Iso9660, ReportsMissingPath)
{
    TempIso image(build_iso({1, 2, 3}));
    cellforge::loader::IsoImage iso;
    std::string error;
    ASSERT_TRUE(iso.open(image.path().string(), error)) << error;

    std::vector<std::uint8_t> actual;
    EXPECT_FALSE(iso.read_file("PS3_GAME/USRDIR/MISSING.BIN", actual, error));
    EXPECT_NE(error.find("not found"), std::string::npos);
}

TEST(Iso9660, RejectsDirectoryAsFile)
{
    TempIso image(build_iso({1, 2, 3}));
    cellforge::loader::IsoImage iso;
    std::string error;
    ASSERT_TRUE(iso.open(image.path().string(), error)) << error;

    std::vector<std::uint8_t> actual;
    EXPECT_FALSE(iso.read_file("PS3_GAME/USRDIR", actual, error));
    EXPECT_NE(error.find("directory"), std::string::npos);
}

TEST(Iso9660, RejectsBadPrimaryVolumeDescriptor)
{
    std::vector<std::uint8_t> image(17 * kSector, 0);
    TempIso bad(image);
    cellforge::loader::IsoImage iso;
    std::string error;
    EXPECT_FALSE(iso.open(bad.path().string(), error));
    EXPECT_NE(error.find("ISO9660"), std::string::npos);
}

TEST(Iso9660, DetectsImageMagic)
{
    const std::vector<std::uint8_t> image = build_iso({1});
    EXPECT_TRUE(cellforge::loader::is_iso9660_image(image.data(), image.size()));
    EXPECT_FALSE(cellforge::loader::is_iso9660_image(image.data(), 100));
}
