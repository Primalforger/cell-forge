#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace cellforge::loader {

struct SelfAppKey
{
    std::uint16_t revision = 0;
    std::array<std::uint8_t, 32> erk{};
    std::array<std::uint8_t, 16> riv{};
};

std::span<const SelfAppKey> default_self_app_keys();

} // namespace cellforge::loader
