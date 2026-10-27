#include "iso9660.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace cellforge::loader {

namespace {

constexpr std::size_t kSectorSize = 2048;
constexpr std::size_t kPrimaryVolumeDescriptorSector = 16;
constexpr std::size_t kPvdRootRecordOffset = 156;
constexpr std::uint64_t kMaxDirectoryBytes = 16ull * 1024 * 1024;
constexpr std::uint64_t kMaxFileBytes = 512ull * 1024 * 1024;

std::uint16_t read_le16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t read_le32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool parse_record(const std::uint8_t* record, std::size_t available, IsoEntry& entry,
                  std::string& name)
{
    if (available < 34)
    {
        return false;
    }
    const std::size_t length = record[0];
    if (length < 34 || length > available)
    {
        return false;
    }
    const std::size_t name_length = record[32];
    if (name_length == 0 || 33 + name_length > length)
    {
        return false;
    }

    entry.extent = read_le32(record + 2);
    entry.size = read_le32(record + 10);
    entry.directory = (record[25] & 0x02) != 0;
    name.assign(reinterpret_cast<const char*>(record + 33), name_length);
    return true;
}

std::string normalize_name(std::string name)
{
    const std::size_t version = name.find(';');
    if (version != std::string::npos)
    {
        name.erase(version);
    }
    while (!name.empty() && name.back() == '.')
    {
        name.pop_back();
    }
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}

bool equal_name(const std::string& left, const std::string& right)
{
    return normalize_name(left) == normalize_name(right);
}

std::vector<std::string> split_path(const std::string& path, std::string& error)
{
    std::vector<std::string> parts;
    std::string current;
    for (char c : path)
    {
        if (c == '/' || c == '\\')
        {
            if (!current.empty())
            {
                parts.push_back(current);
                current.clear();
            }
            continue;
        }
        current.push_back(c);
    }
    if (!current.empty())
    {
        parts.push_back(current);
    }

    for (const std::string& part : parts)
    {
        if (part == "." || part == "..")
        {
            error = "ISO path must not contain '.' or '..' components";
            return {};
        }
    }
    return parts;
}

} // namespace

IsoImage::~IsoImage() = default;

bool is_iso9660_image(const std::uint8_t* data, std::size_t size)
{
    return data != nullptr && size >= kPrimaryVolumeDescriptorSector * kSectorSize + 6 &&
           data[kPrimaryVolumeDescriptorSector * kSectorSize] == 1 &&
           std::memcmp(data + kPrimaryVolumeDescriptorSector * kSectorSize + 1, "CD001", 5) == 0;
}

bool IsoImage::open(const std::string& path, std::string& error)
{
    error.clear();
    file_.close();
    file_.open(path, std::ios::binary);
    if (!file_)
    {
        error = "cannot open ISO image";
        return false;
    }

    file_.seekg(0, std::ios::end);
    const std::streamoff end = file_.tellg();
    if (end < 0)
    {
        error = "cannot determine ISO image size";
        return false;
    }
    file_size_ = static_cast<std::uint64_t>(end);

    if (file_size_ < (kPrimaryVolumeDescriptorSector + 1) * kSectorSize)
    {
        error = "ISO image is too small to contain a primary volume descriptor";
        return false;
    }

    std::array<std::uint8_t, kSectorSize> pvd{};
    file_.seekg(static_cast<std::streamoff>(kPrimaryVolumeDescriptorSector * kSectorSize));
    if (!file_.read(reinterpret_cast<char*>(pvd.data()), pvd.size()))
    {
        error = "cannot read ISO primary volume descriptor";
        return false;
    }

    if (pvd[0] != 1 || std::memcmp(pvd.data() + 1, "CD001", 5) != 0)
    {
        error = "not an ISO9660 image (bad primary volume descriptor)";
        return false;
    }

    const std::uint16_t block_size = read_le16(pvd.data() + 128);
    if (block_size != kSectorSize)
    {
        error = "unsupported ISO9660 logical block size";
        return false;
    }
    block_size_ = block_size;

    std::string root_name;
    if (!parse_record(pvd.data() + kPvdRootRecordOffset,
                      kSectorSize - kPvdRootRecordOffset, root_, root_name) ||
        !root_.directory)
    {
        error = "ISO9660 root directory record is invalid";
        return false;
    }

    return true;
}

bool IsoImage::read_entry(const IsoEntry& entry, std::size_t limit,
                          std::vector<std::uint8_t>& data, std::string& error)
{
    error.clear();
    if (!file_)
    {
        error = "ISO image is not open";
        return false;
    }
    if (entry.size > limit)
    {
        error = "ISO entry exceeds the configured size limit";
        return false;
    }
    const std::uint64_t offset = entry.extent * block_size_;
    if (offset > file_size_ || entry.size > file_size_ - offset)
    {
        error = "ISO entry points outside the image";
        return false;
    }

    data.resize(static_cast<std::size_t>(entry.size));
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset));
    if (!data.empty() && !file_.read(reinterpret_cast<char*>(data.data()),
                                     static_cast<std::streamsize>(data.size())))
    {
        error = "cannot read ISO entry";
        data.clear();
        return false;
    }
    return true;
}

bool IsoImage::read_directory(const IsoEntry& entry, std::vector<std::uint8_t>& data,
                              std::string& error)
{
    if (!entry.directory)
    {
        error = "ISO entry is not a directory";
        return false;
    }
    return read_entry(entry, static_cast<std::size_t>(kMaxDirectoryBytes), data, error);
}

bool IsoImage::find(const std::string& path, IsoEntry& entry, std::string& error)
{
    error.clear();
    if (!file_)
    {
        error = "ISO image is not open";
        return false;
    }

    const std::vector<std::string> parts = split_path(path, error);
    if (!error.empty())
    {
        return false;
    }
    if (parts.empty())
    {
        entry = root_;
        return true;
    }

    IsoEntry current = root_;
    for (std::size_t index = 0; index < parts.size(); index++)
    {
        std::vector<std::uint8_t> directory;
        if (!read_directory(current, directory, error))
        {
            return false;
        }

        bool found = false;
        std::size_t offset = 0;
        while (offset + 1 < directory.size())
        {
            if (directory[offset] == 0)
            {
                offset = ((offset / kSectorSize) + 1) * kSectorSize;
                continue;
            }
            IsoEntry candidate;
            std::string name;
            if (!parse_record(directory.data() + offset, directory.size() - offset,
                              candidate, name))
            {
                error = "ISO directory record is invalid";
                return false;
            }
            const bool special = name.size() == 1 && (name[0] == 0 || name[0] == 1);
            if (!special && equal_name(name, parts[index]))
            {
                current = candidate;
                found = true;
                break;
            }
            offset += directory[offset];
        }

        if (!found)
        {
            error = "ISO path not found: " + path;
            return false;
        }
        if (index + 1 < parts.size() && !current.directory)
        {
            error = "ISO path component is not a directory: " + parts[index];
            return false;
        }
    }

    entry = current;
    return true;
}

bool IsoImage::read_file(const std::string& path, std::vector<std::uint8_t>& data,
                         std::string& error)
{
    IsoEntry entry;
    if (!find(path, entry, error))
    {
        return false;
    }
    if (entry.directory)
    {
        error = "ISO path names a directory: " + path;
        return false;
    }
    return read_entry(entry, static_cast<std::size_t>(kMaxFileBytes), data, error);
}

} // namespace cellforge::loader
