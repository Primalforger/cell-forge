#pragma once

#include <cstdint>
#include <string_view>

namespace cellforge::device {

// FNID -- the guest-visible identity of an exported symbol.
//
// RPCS3 dispatches module exports by a 32-bit id hashed from the symbol name,
// never by the name itself (`ppu_module_manager::access_static_function`,
// PPUModule.cpp:118). The name is kept alongside purely so diagnostics can say
// which symbol collided.
//
// The id is the first four bytes of SHA-1 over the name followed by a fixed
// 16-byte suffix, read little-endian (`ppu_generate_id`, PPUModule.cpp:60).
std::uint32_t generate_fnid(std::string_view name);

} // namespace cellforge::device