#include "self.h"

#include "aes.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace cellforge::loader {

namespace {

constexpr std::uint32_t kSceMagic = 0x53434500;
constexpr std::uint32_t kElfMagic = 0x7f454c46;
constexpr std::uint32_t kProgramTypeApp = 4;
constexpr std::uint16_t kDebugFlag = 0x8000;

constexpr std::size_t kSceHeaderSize = 0x20;
constexpr std::size_t kExtHeaderSize = 0x50;
constexpr std::size_t kProgramHeaderInfoSize = 0x20;
constexpr std::size_t kElfHeaderSize = 0x40;
constexpr std::size_t kElfProgramHeaderSize = 0x38;
constexpr std::size_t kElfSectionHeaderSize = 0x40;
constexpr std::size_t kMetadataInfoSize = 0x40;
constexpr std::size_t kMetadataHeaderSize = 0x20;
constexpr std::size_t kMetadataSectionSize = 0x30;

constexpr std::size_t kMaxProgramHeaders = 4096;
constexpr std::size_t kMaxSections = 4096;
constexpr std::size_t kMaxKeys = 4096;
constexpr std::uint64_t kMaxElfSize = 512ull * 1024 * 1024;

std::uint16_t be16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t be32(const std::uint8_t* p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::uint64_t be64(const std::uint8_t* p)
{
    std::uint64_t value = 0;
    for (int i = 0; i < 8; i++)
    {
        value = (value << 8) | p[i];
    }
    return value;
}

bool has_range(std::size_t size, std::uint64_t offset, std::uint64_t length)
{
    return offset <= size && length <= size - offset;
}

struct ProgramHeader
{
    std::uint32_t type = 0;
    std::uint32_t flags = 0;
    std::uint64_t offset = 0;
    std::uint64_t vaddr = 0;
    std::uint64_t filesz = 0;
    std::uint64_t memsz = 0;
};

struct SectionHeader
{
    std::uint64_t data_offset = 0;
    std::uint64_t data_size = 0;
    std::uint32_t type = 0;
    std::uint32_t program_idx = 0;
    std::uint32_t encrypted = 0;
    std::uint32_t key_idx = 0;
    std::uint32_t iv_idx = 0;
    std::uint32_t compressed = 0;
};

SelfDecryptResult fail(std::string message, bool was_self = true)
{
    SelfDecryptResult result;
    result.was_self = was_self;
    result.error = std::move(message);
    return result;
}

bool all_zero(const std::uint8_t* data, std::size_t size)
{
    for (std::size_t i = 0; i < size; i++)
    {
        if (data[i] != 0)
        {
            return false;
        }
    }
    return true;
}

void copy_section(std::vector<std::uint8_t>& elf, const ProgramHeader& phdr,
                  const std::uint8_t* source, std::size_t size)
{
    if (phdr.filesz < size || phdr.offset > elf.size() ||
        size > elf.size() - static_cast<std::size_t>(phdr.offset))
    {
        return;
    }
    std::memcpy(elf.data() + phdr.offset, source, size);
}

} // namespace

bool is_self_image(const std::uint8_t* data, std::size_t size)
{
    return data != nullptr && size >= 4 && be32(data) == kSceMagic;
}

SelfDecryptResult decrypt_self(const std::uint8_t* data, std::size_t size,
                               std::span<const SelfAppKey> keys)
{
    if (data == nullptr)
    {
        return fail("SELF image is truncated", false);
    }
    if (size < 4 || be32(data) != kSceMagic)
    {
        return fail("not a SELF image", false);
    }
    if (size < kSceHeaderSize + kExtHeaderSize)
    {
        return fail("SELF image is truncated");
    }
    if (keys.empty())
    {
        keys = default_self_app_keys();
    }

    SelfDecryptResult result;
    result.was_self = true;

    const std::uint16_t flags = be16(data + 8);
    const std::uint32_t metadata_offset = be32(data + 12);
    const std::uint64_t header_size = be64(data + 16);
    const std::uint64_t encrypted_size = be64(data + 24);
    if (header_size > size || encrypted_size > size || header_size < kSceHeaderSize)
    {
        return fail("SELF header sizes are invalid");
    }

    const std::uint8_t* ext = data + kSceHeaderSize;
    if (kSceHeaderSize + kExtHeaderSize > header_size)
    {
        return fail("SELF extended header is truncated");
    }
    const std::uint64_t program_offset = be64(ext + 8);
    const std::uint64_t elf_offset = be64(ext + 16);
    const std::uint64_t program_header_offset = be64(ext + 24);
    const std::uint64_t section_header_offset = be64(ext + 32);
    const std::uint64_t supplemental_offset = be64(ext + 56);
    const std::uint64_t supplemental_size = be64(ext + 64);

    if (!has_range(size, program_offset, kProgramHeaderInfoSize) ||
        !has_range(size, elf_offset, kElfHeaderSize))
    {
        return fail("SELF program or ELF header is outside the image");
    }

    const std::uint8_t* program = data + program_offset;
    result.program_type = be32(program + 12);
    result.program_version = be64(program + 16);
    result.revision = flags;
    if (result.program_type != kProgramTypeApp)
    {
        return fail("unsupported SELF program type");
    }

    if (supplemental_offset != 0 && supplemental_size != 0)
    {
        if (!has_range(size, supplemental_offset, supplemental_size))
        {
            return fail("SELF supplemental header is outside the image");
        }
        std::uint64_t offset = supplemental_offset;
        std::uint64_t remaining = supplemental_size;
        while (remaining != 0)
        {
            if (remaining < 16 || !has_range(size, offset, 16))
            {
                return fail("SELF supplemental header is truncated");
            }
            const std::uint8_t* header = data + offset;
            const std::uint32_t type = be32(header);
            const std::uint32_t length = be32(header + 4);
            if (type == 3)
            {
                return fail("NPDRM SELF images are not supported");
            }
            if (length < 16 || length > remaining)
            {
                return fail("SELF supplemental header has an invalid size");
            }
            offset += length;
            remaining -= length;
        }
    }

    const std::uint8_t* elf_header = data + elf_offset;
    if (be32(elf_header) != kElfMagic || elf_header[4] != 2 || elf_header[5] != 2)
    {
        return fail("SELF does not contain a big-endian ELF64 image");
    }

    const std::uint64_t entry = be64(elf_header + 24);
    const std::uint64_t phoff = be64(elf_header + 32);
    const std::uint64_t shoff = be64(elf_header + 40);
    const std::uint16_t phentsize = be16(elf_header + 54);
    const std::uint16_t phnum = be16(elf_header + 56);
    const std::uint16_t shentsize = be16(elf_header + 58);
    const std::uint16_t shnum = be16(elf_header + 60);

    if (entry == 0 || phnum == 0 || phentsize != kElfProgramHeaderSize ||
        phnum > kMaxProgramHeaders || (shnum != 0 && shentsize != kElfSectionHeaderSize) ||
        shnum > kMaxSections)
    {
        return fail("SELF ELF header is not supported");
    }
    if (!has_range(size, program_header_offset, static_cast<std::uint64_t>(phnum) * phentsize))
    {
        return fail("SELF program header table is outside the image");
    }

    std::vector<ProgramHeader> program_headers;
    program_headers.reserve(phnum);
    for (std::uint16_t i = 0; i < phnum; i++)
    {
        const std::uint8_t* header = data + program_header_offset + i * phentsize;
        ProgramHeader parsed;
        parsed.type = be32(header);
        parsed.flags = be32(header + 4);
        parsed.offset = be64(header + 8);
        parsed.vaddr = be64(header + 16);
        parsed.filesz = be64(header + 32);
        parsed.memsz = be64(header + 40);
        program_headers.push_back(parsed);
    }

    std::uint64_t elf_size = kElfHeaderSize;
    elf_size = std::max(elf_size, phoff + static_cast<std::uint64_t>(phnum) * phentsize);
    if (shnum != 0)
    {
        elf_size = std::max(elf_size, shoff + static_cast<std::uint64_t>(shnum) * shentsize);
    }
    for (const ProgramHeader& header : program_headers)
    {
        if (header.filesz > kMaxElfSize || header.offset > kMaxElfSize - header.filesz)
        {
            return fail("SELF segment exceeds the ELF size limit");
        }
        elf_size = std::max(elf_size, header.offset + header.filesz);
    }
    if (elf_size > kMaxElfSize)
    {
        return fail("SELF ELF image exceeds the size limit");
    }

    if (metadata_offset > header_size ||
        header_size - metadata_offset < kSceHeaderSize + kMetadataInfoSize + kMetadataHeaderSize)
    {
        return fail("SELF metadata header is truncated");
    }
    const std::uint64_t metadata_info_offset = metadata_offset + kSceHeaderSize;
    const std::uint64_t metadata_headers_offset = metadata_info_offset + kMetadataInfoSize;
    if (!has_range(size, metadata_info_offset, kMetadataInfoSize))
    {
        return fail("SELF metadata info is outside the image");
    }
    const std::size_t metadata_headers_size =
        static_cast<std::size_t>(header_size - metadata_headers_offset);
    if (!has_range(size, metadata_headers_offset, metadata_headers_size))
    {
        return fail("SELF metadata headers are outside the image");
    }

    std::array<std::uint8_t, kMetadataInfoSize> metadata_info{};
    std::memcpy(metadata_info.data(), data + metadata_info_offset, metadata_info.size());
    if ((flags & kDebugFlag) == 0)
    {
        const SelfAppKey* selected = nullptr;
        for (const SelfAppKey& key : keys)
        {
            if (key.revision == flags)
            {
                selected = &key;
                break;
            }
        }
        if (selected == nullptr)
        {
            return fail("no APP SELF key for the image revision");
        }
        Aes aes(selected->erk);
        aes_cbc_decrypt(aes, selected->riv.data(), metadata_info.data(), metadata_info.data(),
                        metadata_info.size());
    }

    if (!all_zero(metadata_info.data() + 16, 16) || !all_zero(metadata_info.data() + 48, 16))
    {
        return fail("failed to decrypt SELF metadata info");
    }

    const std::uint8_t* metadata_key = metadata_info.data();
    const std::uint8_t* metadata_iv = metadata_info.data() + 32;
    std::vector<std::uint8_t> metadata_headers(metadata_headers_size);
    Aes metadata_aes(std::span<const std::uint8_t>(metadata_key, 16));
    aes_ctr_crypt(metadata_aes, metadata_iv, data + metadata_headers_offset,
                  metadata_headers.data(), metadata_headers.size());

    if (metadata_headers.size() < kMetadataHeaderSize)
    {
        return fail("SELF metadata header is truncated");
    }
    const std::uint32_t section_count = be32(metadata_headers.data() + 12);
    const std::uint32_t key_count = be32(metadata_headers.data() + 16);
    if (section_count > kMaxSections || key_count > kMaxKeys)
    {
        return fail("SELF metadata contains too many sections or keys");
    }

    const std::size_t sections_offset = kMetadataHeaderSize;
    const std::uint64_t keys_offset =
        sections_offset + static_cast<std::uint64_t>(section_count) * kMetadataSectionSize;
    const std::uint64_t keys_size = static_cast<std::uint64_t>(key_count) * 16;
    if (keys_offset > metadata_headers.size() ||
        keys_size > metadata_headers.size() - keys_offset)
    {
        return fail("SELF metadata key table is truncated");
    }

    std::vector<SectionHeader> sections;
    sections.reserve(section_count);
    for (std::uint32_t i = 0; i < section_count; i++)
    {
        const std::uint8_t* header = metadata_headers.data() + sections_offset + i * kMetadataSectionSize;
        SectionHeader parsed;
        parsed.data_offset = be64(header);
        parsed.data_size = be64(header + 8);
        parsed.type = be32(header + 16);
        parsed.program_idx = be32(header + 20);
        parsed.encrypted = be32(header + 32);
        parsed.key_idx = be32(header + 36);
        parsed.iv_idx = be32(header + 40);
        parsed.compressed = be32(header + 44);
        sections.push_back(parsed);
    }

    std::vector<std::uint8_t> elf(static_cast<std::size_t>(elf_size), 0);
    std::memcpy(elf.data(), elf_header, kElfHeaderSize);
    std::memcpy(elf.data() + phoff, data + program_header_offset,
                static_cast<std::size_t>(phnum) * phentsize);
    if (shnum != 0)
    {
        if (section_header_offset == 0)
        {
            return fail("SELF has an ELF section table but no section header offset");
        }
        if (!has_range(size, section_header_offset,
                       static_cast<std::uint64_t>(shnum) * shentsize))
        {
            return fail("SELF section header table is outside the image");
        }
        std::memcpy(elf.data() + shoff, data + section_header_offset,
                    static_cast<std::size_t>(shnum) * shentsize);
    }

    for (const SectionHeader& section : sections)
    {
        if (section.type != 2)
        {
            continue;
        }
        if (section.program_idx >= program_headers.size())
        {
            return fail("SELF section names an invalid program header");
        }
        if (!has_range(size, section.data_offset, section.data_size))
        {
            return fail("SELF section data is outside the image");
        }

        const ProgramHeader& program = program_headers[section.program_idx];
        const auto* source = data + section.data_offset;
        std::vector<std::uint8_t> decrypted;
        if (section.encrypted == 3)
        {
            if (section.key_idx >= key_count || section.iv_idx >= key_count)
            {
                return fail("SELF section key index is out of range");
            }
            const std::uint8_t* section_key = metadata_headers.data() + keys_offset + section.key_idx * 16;
            const std::uint8_t* section_iv = metadata_headers.data() + keys_offset + section.iv_idx * 16;
            decrypted.resize(static_cast<std::size_t>(section.data_size));
            Aes section_aes(std::span<const std::uint8_t>(section_key, 16));
            aes_ctr_crypt(section_aes, section_iv, source, decrypted.data(), decrypted.size());
            source = decrypted.data();
            result.decrypted_sections++;
        }

        if (program.filesz > kMaxElfSize || program.offset > elf.size() ||
            program.filesz > elf.size() - static_cast<std::size_t>(program.offset))
        {
            return fail("SELF section targets data outside the ELF image");
        }

        if (section.compressed == 2)
        {
            uLongf destination_size = static_cast<uLongf>(program.filesz);
            const int status = uncompress(elf.data() + program.offset, &destination_size,
                                          source, static_cast<uLong>(section.data_size));
            if (status != Z_OK || destination_size > program.filesz)
            {
                return fail("failed to decompress a SELF section");
            }
            result.decompressed_sections++;
        }
        else
        {
            if (section.data_size > program.filesz)
            {
                return fail("SELF section is larger than its program header");
            }
            copy_section(elf, program, source, static_cast<std::size_t>(section.data_size));
        }
    }

    result.ok = true;
    result.elf = std::move(elf);
    return result;
}

} // namespace cellforge::loader
