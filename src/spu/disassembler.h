#pragma once

#include "decoder.h"
#include "state.h"

#include <cstddef>
#include <string>

namespace cellforge::spu {

std::string spu_opcode_name(SpuOpcode op);
std::string spu_disassemble(std::uint32_t word, std::uint32_t pc = 0);
std::string spu_state_dump(const SpuState& state, std::size_t instruction_count = 8);

}
