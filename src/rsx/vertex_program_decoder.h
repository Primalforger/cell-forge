#pragma once

#include "fifo.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cellforge::rsx {

enum class VertexRegisterType : u8
{
	invalid = 0,
	temporary = 1,
	input = 2,
	constant = 3,
};

struct VertexSource
{
	VertexRegisterType type = VertexRegisterType::invalid;
	u32 index = 0;
	std::array<u8, 4> swizzle{0, 1, 2, 3};
	bool negate = false;
};

struct VertexInstructionIr
{
	u32 index = 0;
	std::array<u32, 4> raw{};
	u32 vector_opcode = 0;
	std::string vector_name;
	bool vector_supported = false;
	u32 scalar_opcode = 0;
	std::string scalar_name;
	bool scalar_supported = false;
	std::array<VertexSource, 3> sources{};
	bool vector_result = false;
	u32 vector_temporary = 0;
	u32 scalar_temporary = 0;
	u32 result_register = 0;
	bool vector_writes_result = false;
	bool scalar_writes_result = false;
	u8 vector_write_mask = 0;
	u8 scalar_write_mask = 0;
	u8 condition = 0;
	bool condition_test = false;
	bool saturate = false;
	bool indexed_constant = false;
	bool end = false;
};

struct VertexProgramDecodeResult
{
	bool valid = false;
	std::vector<VertexInstructionIr> instructions;
	std::vector<std::string> errors;
};

// Decodes the RSX packed D0/D1/D2/D3 instruction format. The words are already
// in the host-order representation produced by the GCM shader capture path.
VertexProgramDecodeResult decode_vertex_program(std::span<const u32> words,
                                                u32 start_instruction = 0);

std::string vertex_program_ir_json(const VertexProgramDecodeResult& decoded);

} // namespace cellforge::rsx
