#pragma once

#include "self_app_keys.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cellforge::loader {

struct SelfDecryptResult
{
    bool ok = false;
    bool was_self = false;
    std::vector<std::uint8_t> elf;
    std::uint32_t program_type = 0;
    std::uint16_t revision = 0;
    std::uint64_t program_version = 0;
    std::size_t decrypted_sections = 0;
    std::size_t decompressed_sections = 0;
    std::string error;
};

bool is_self_image(const std::uint8_t* data, std::size_t size);

SelfDecryptResult decrypt_self(const std::uint8_t* data, std::size_t size,
                               std::span<const SelfAppKey> keys = {});

} // namespace cellforge::loader
