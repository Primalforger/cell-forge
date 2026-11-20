#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace cellforge::loader {

struct IsoEntry
{
    std::uint64_t extent = 0;
    std::uint64_t size = 0;
    bool directory = false;
};

struct IsoListedEntry
{
    std::string path;
    std::uint64_t size = 0;
    bool directory = false;
};

class IsoImage
{
public:
    IsoImage() = default;
    ~IsoImage();

    IsoImage(const IsoImage&) = delete;
    IsoImage& operator=(const IsoImage&) = delete;

    bool open(const std::string& path, std::string& error);
    bool find(const std::string& path, IsoEntry& entry, std::string& error);
    bool read_file(const std::string& path, std::vector<std::uint8_t>& data, std::string& error);
    bool list_entries(std::vector<IsoListedEntry>& entries, std::string& error);

private:
    bool read_entry(const IsoEntry& entry, std::size_t limit,
                    std::vector<std::uint8_t>& data, std::string& error);
    bool read_directory(const IsoEntry& entry, std::vector<std::uint8_t>& data, std::string& error);

    std::ifstream file_;
    std::uint64_t file_size_ = 0;
    std::uint32_t block_size_ = 2048;
    IsoEntry root_{};
    IsoEntry joliet_root_{};
    bool joliet_ = false;
};

bool is_iso9660_image(const std::uint8_t* data, std::size_t size);

} // namespace cellforge::loader
