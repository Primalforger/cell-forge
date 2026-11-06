#pragma once

#include "fifo.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cellforge::rsx {

enum class FragmentRegisterType : u8
{
	temporary = 0,
	input = 1,
	constant = 2,
	invalid = 3,
};

struct FragmentSource
{
	FragmentRegisterType type = FragmentRegisterType::invalid;
	u32 index = 0;
	bool index_valid = false;
	bool fp16 = false;
	std::array<u8, 4> swizzle{0, 1, 2, 3};
	bool negate = false;
	bool absolute = false;
};

struct FragmentInstructionIr
{
	u32 slot = 0;
	std::array<u32, 4> raw_words{};
	u32 opcode = 0;
	std::string opcode_name;
	std::string category;
	bool known_opcode = false;
	bool end = false;
	u32 destination = 0;
	bool fp16_destination = false;
	bool no_destination = false;
	u8 write_mask = 0;
	bool set_condition = false;
	bool saturate = false;
	u8 precision = 0;
	u8 input_attribute = 0;
	u8 texture_unit = 0;
	bool texture_expansion = false;
	std::array<FragmentSource, 3> sources{};
	bool conditional = false;
	bool has_constant_slot = false;
	std::array<u32, 4> constant_words{};
};

struct FragmentProgramDecodeResult
{
	bool valid = false;
	u32 shader_control = 0;
	u8 register_count = 0;
	bool depth_export = false;
	bool exports_32bit = false;
	bool writes_color = false;
	bool uses_texture = false;
	bool uses_control_flow = false;
	std::vector<FragmentInstructionIr> instructions;
	std::vector<std::string> errors;
};

FragmentProgramDecodeResult decode_fragment_program(std::span<const u8> bytes,
	                                                 u32 shader_control);
std::string fragment_program_ir_json(const FragmentProgramDecodeResult& decoded);

} // namespace cellforge::rsx
