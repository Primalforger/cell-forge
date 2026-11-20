#pragma once

#include "decoder.h"

#include <cstdint>
#include <string>

namespace cellforge::ppu {

std::string ppu_opcode_name(PpuOpcode op);
std::string ppu_disassemble(std::uint32_t word, std::uint64_t pc = 0);

}
