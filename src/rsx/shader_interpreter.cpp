#include "shader_interpreter.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

namespace cellforge::rsx {
namespace {

constexpr u32 kMaxInstructions = 4096;
constexpr u32 kNoVertexRegister = 0xffffffffu;

ShaderVec4 swizzle(const ShaderVec4& value, const std::array<u8, 4>& selectors)
{
	return {value[selectors[0]], value[selectors[1]], value[selectors[2]], value[selectors[3]]};
}

// Inline fragment constants are stored big-endian with each 32-bit word holding
// two 16-bit lanes. RPCS3's write_fragment_constants_to_buffer swaps the bytes
// inside every lane before reinterpreting the result as float32
// (ProgramStateCache.cpp). The decoder already loaded the words as little
// endian, so swapping adjacent bytes here reproduces that transform.
ShaderVec4 decode_fragment_constant(const std::array<u32, 4>& words)
{
	ShaderVec4 value{};
	for (u32 component = 0; component < 4; ++component)
	{
		const u32 word = words[component];
		const u32 swapped = ((word >> 8) & 0x00ff00ffu) | ((word << 8) & 0xff00ff00u);
		value[component] = std::bit_cast<float>(swapped);
	}
	return value;
}

bool read_vertex_source(const VertexSource& source, const VertexShaderInputs& inputs,
                        const VertexShaderResult& state, ShaderVec4& value,
                        std::string& error)
{
	ShaderVec4 raw{};
	switch (source.type)
	{
	case VertexRegisterType::input:
		if (source.index >= inputs.attributes.size() || !inputs.attributes_valid.test(source.index))
		{
			error = "vertex input attribute " + std::to_string(source.index) + " was not supplied";
			return false;
		}
		raw = inputs.attributes[source.index];
		break;
	case VertexRegisterType::constant:
		if (source.index >= inputs.constants.size() || !inputs.constants_valid.test(source.index))
		{
			error = "vertex constant " + std::to_string(source.index) + " was not supplied";
			return false;
		}
		raw = inputs.constants[source.index];
		break;
	case VertexRegisterType::temporary:
		if (source.index >= state.temporaries.size() || !state.temporaries_written.test(source.index))
		{
			error = "vertex temporary " + std::to_string(source.index) + " was read before it was written";
			return false;
		}
		raw = state.temporaries[source.index];
		break;
	case VertexRegisterType::invalid:
			error = "vertex instruction reads an invalid source register";
			return false;
	}
	value = swizzle(raw, source.swizzle);
	if (source.negate)
	{
		for (float& component : value) component = -component;
	}
	return true;
}

bool read_fragment_source(const FragmentSource& source, const FragmentShaderInputs& inputs,
                          const FragmentShaderResult& state, const ShaderVec4& constant_value,
                          ShaderVec4& value, std::string& error)
{
	ShaderVec4 raw{};
	switch (source.type)
	{
	case FragmentRegisterType::temporary:
		if (!source.index_valid || source.index >= state.registers.size())
		{
			error = "fragment temporary source was not supplied";
			return false;
		}
		if (source.fp16)
		{
			if (!state.half_registers_written.test(source.index))
			{
				error = "fragment half temporary " + std::to_string(source.index) +
				        " was read before it was written";
				return false;
			}
			raw = state.half_registers[source.index];
		}
		else if (state.registers_written.test(source.index))
		{
			raw = state.registers[source.index];
		}
		else if (source.index < inputs.temporaries.size() &&
		         inputs.temporaries_valid.test(source.index))
		{
			raw = inputs.temporaries[source.index];
		}
		else
		{
			error = "fragment temporary " + std::to_string(source.index) +
			        " was read before it was written";
			return false;
		}
		break;
	case FragmentRegisterType::input:
		if (!source.index_valid || source.index >= inputs.attributes.size() ||
		    !inputs.attributes_valid.test(source.index))
		{
			error = "fragment input attribute was not supplied";
			return false;
		}
		raw = inputs.attributes[source.index];
		break;
	case FragmentRegisterType::constant:
		raw = constant_value;
		break;
	case FragmentRegisterType::invalid:
		error = "fragment instruction reads an invalid source register";
		return false;
	}
	value = swizzle(raw, source.swizzle);
	for (float& component : value)
	{
		if (source.absolute) component = std::abs(component);
		if (source.negate) component = -component;
	}
	return true;
}

} // namespace

VertexShaderResult execute_vertex_program(const VertexProgramDecodeResult& program,
                                          const VertexShaderInputs& inputs)
{
	VertexShaderResult out;
	for (ShaderVec4& output : out.outputs) output = {0.f, 0.f, 0.f, 1.f};
	if (!program.valid)
	{
		out.errors.emplace_back("vertex program decode result is invalid");
		return out;
	}
	if (program.instructions.empty() || program.instructions.size() > kMaxInstructions)
	{
		out.errors.emplace_back("vertex program instruction count is empty or exceeds the execution bound");
		return out;
	}

	for (const VertexInstructionIr& instruction : program.instructions)
	{
		if (!instruction.vector_supported || (instruction.vector_opcode != 0 &&
		    instruction.vector_opcode != 1 && instruction.vector_opcode != 2 &&
		    instruction.vector_opcode != 3 && instruction.vector_opcode != 4 &&
		    instruction.vector_opcode != 7 &&
		    instruction.vector_opcode != 14 && instruction.vector_opcode != 15))
		{
			out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) +
			                        " uses unsupported vector opcode " + instruction.vector_name);
			return out;
		}
		if (!instruction.scalar_supported ||
		    (instruction.scalar_opcode != 0 && instruction.scalar_opcode != 2))
		{
			out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) +
			                        " uses unsupported scalar opcode " + instruction.scalar_name);
			return out;
		}
		if (instruction.condition != 7 || instruction.condition_test || instruction.indexed_constant)
		{
			out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) +
			                        " uses an unsupported condition or indexed constant");
			return out;
		}
		if (instruction.vector_opcode == 0 && instruction.scalar_opcode == 0)
		{
			if (instruction.end) break;
			continue;
		}

		if (instruction.vector_opcode != 0)
		{
			ShaderVec4 source0{};
			std::string source_error;
			if (!read_vertex_source(instruction.sources[0], inputs, out, source0, source_error))
			{
				out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
				return out;
			}
			ShaderVec4 value = source0;
			if (instruction.vector_opcode == 3)
			{
				ShaderVec4 source2{};
				if (!read_vertex_source(instruction.sources[2], inputs, out, source2, source_error))
				{
					out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
					return out;
				}
				for (u32 component = 0; component < 4; ++component)
				{
					value[component] += source2[component];
				}
			}
			else if (instruction.vector_opcode == 2 || instruction.vector_opcode == 4)
			{
				ShaderVec4 source1{};
				if (!read_vertex_source(instruction.sources[1], inputs, out, source1, source_error))
				{
					out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
					return out;
				}
				for (u32 component = 0; component < 4; ++component)
				{
					value[component] *= source1[component];
				}
				if (instruction.vector_opcode == 4)
				{
					ShaderVec4 source2{};
					if (!read_vertex_source(instruction.sources[2], inputs, out, source2, source_error))
					{
						out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
						return out;
					}
					for (u32 component = 0; component < 4; ++component)
					{
						value[component] += source2[component];
					}
				}
			}
			else if (instruction.vector_opcode == 7)
			{
				ShaderVec4 source1{};
				if (!read_vertex_source(instruction.sources[1], inputs, out, source1, source_error))
				{
					out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
					return out;
				}
				float dot = 0.f;
				for (u32 component = 0; component < 4; ++component)
				{
					dot += source0[component] * source1[component];
				}
				value.fill(dot);
			}
			else if (instruction.vector_opcode == 14)
			{
				for (float& component : value) component -= std::floor(component);
			}
			else if (instruction.vector_opcode == 15)
			{
				for (float& component : value) component = std::floor(component);
			}
			if (instruction.saturate)
			{
				for (float& component : value) component = std::clamp(component, 0.f, 1.f);
			}

			if (instruction.vector_writes_result)
			{
				if (instruction.result_register >= out.outputs.size())
				{
					out.errors.emplace_back("vertex result register is outside the modeled output bank");
					return out;
				}
				for (u32 component = 0; component < 4; ++component)
				{
					if ((instruction.vector_write_mask & (1u << component)) != 0)
					{
						out.outputs[instruction.result_register][component] = value[component];
					}
				}
				out.outputs_written.set(instruction.result_register);
			}
			if (instruction.vector_temporary != 0x3f)
			{
				for (u32 component = 0; component < 4; ++component)
				{
					if ((instruction.vector_write_mask & (1u << component)) != 0)
					{
						out.temporaries[instruction.vector_temporary][component] = value[component];
					}
				}
				out.temporaries_written.set(instruction.vector_temporary);
			}
		}

		if (instruction.scalar_opcode != 0)
		{
			ShaderVec4 scalar_source{};
			std::string source_error;
			if (!read_vertex_source(instruction.sources[2], inputs, out, scalar_source, source_error))
			{
				out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
				return out;
			}
			ShaderVec4 scalar_value{};
			if (instruction.scalar_opcode == 2)
			{
				for (u32 component = 0; component < 4; ++component)
				{
					scalar_value[component] = 1.f / scalar_source[component];
				}
			}
			if (instruction.saturate)
			{
				for (float& component : scalar_value) component = std::clamp(component, 0.f, 1.f);
			}
			if (instruction.scalar_writes_result)
			{
				if (instruction.result_register >= out.outputs.size())
				{
					out.errors.emplace_back("vertex result register is outside the modeled output bank");
					return out;
				}
				for (u32 component = 0; component < 4; ++component)
				{
					if ((instruction.scalar_write_mask & (1u << component)) != 0)
					{
						out.outputs[instruction.result_register][component] = scalar_value[component];
					}
				}
				out.outputs_written.set(instruction.result_register);
			}
			if (instruction.scalar_temporary != 0x3f)
			{
				for (u32 component = 0; component < 4; ++component)
				{
					if ((instruction.scalar_write_mask & (1u << component)) != 0)
					{
						out.temporaries[instruction.scalar_temporary][component] = scalar_value[component];
					}
				}
				out.temporaries_written.set(instruction.scalar_temporary);
			}
		}
		if (instruction.end) break;
	}
	out.valid = true;
	return out;
}

FragmentShaderResult execute_fragment_program(const FragmentProgramDecodeResult& program,
                                              const FragmentShaderInputs& inputs)
{
	FragmentShaderResult out;
	if (!program.valid)
	{
		out.errors.emplace_back("fragment program decode result is invalid");
		return out;
	}
	if (program.instructions.empty() || program.instructions.size() > kMaxInstructions)
	{
		out.errors.emplace_back("fragment program instruction count is empty or exceeds the execution bound");
		return out;
	}

	for (const FragmentInstructionIr& instruction : program.instructions)
	{
		const bool is_move = instruction.opcode == 1;
		const bool is_multiply = instruction.opcode == 2;
		const bool is_texture = instruction.opcode == 0x17;
		const bool is_fence = instruction.opcode == 0x3e;
		if (!instruction.known_opcode || (!is_move && !is_multiply && !is_texture && !is_fence))
		{
			out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) +
			                        " uses unsupported opcode " + instruction.opcode_name);
			return out;
		}
		const bool constant_source = instruction.sources[0].type == FragmentRegisterType::constant;
		if (instruction.conditional || instruction.set_condition || instruction.saturate ||
		    (instruction.has_constant_slot && !(is_move && constant_source)))
		{
			out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) +
			                        " uses an unsupported condition, constant slot, or destination modifier");
			return out;
		}
		if (is_fence || instruction.no_destination) continue;

		ShaderVec4 value{};
		std::string source_error;
		const ShaderVec4 constant_value = instruction.has_constant_slot
			? decode_fragment_constant(instruction.constant_words) : ShaderVec4{};
		if (!read_fragment_source(instruction.sources[0], inputs, out, constant_value, value, source_error))
		{
			out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) + ": " + source_error);
			return out;
		}
		if (is_texture)
		{
			const u32 unit = instruction.texture_unit;
			if (unit >= inputs.textures.size() || inputs.textures[unit].texture == nullptr)
			{
				out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) +
				                        " samples unbound texture unit " + std::to_string(unit));
				return out;
			}
			value = sample_texture(*inputs.textures[unit].texture, inputs.textures[unit].sampler,
			                       value[0], value[1]);
		}
		else if (is_multiply)
		{
			ShaderVec4 source1{};
			if (!read_fragment_source(instruction.sources[1], inputs, out, constant_value, source1,
			                          source_error))
			{
				out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) + ": " +
				                        source_error);
				return out;
			}
			for (u32 component = 0; component < 4; ++component)
			{
				value[component] *= source1[component];
			}
		}
		if (instruction.destination >= out.registers.size())
		{
			out.errors.emplace_back("fragment destination is outside the modeled register bank");
			return out;
		}
		std::array<ShaderVec4, 64>& bank =
		    instruction.fp16_destination ? out.half_registers : out.registers;
		std::bitset<64>& written =
		    instruction.fp16_destination ? out.half_registers_written : out.registers_written;
		for (u32 component = 0; component < 4; ++component)
		{
			if ((instruction.write_mask & (1u << component)) != 0)
			{
				bank[instruction.destination][component] = value[component];
			}
		}
		written.set(instruction.destination);
		if (!instruction.fp16_destination && instruction.destination == 0 &&
		    instruction.write_mask != 0)
		{
			out.color = out.registers[0];
			out.color_valid = true;
		}
		if (instruction.end) break;
	}
	out.valid = true;
	return out;
}

u32 fragment_attribute_vertex_register(u32 attribute)
{
	switch (attribute)
	{
	case 0: return 0;  // WPOS
	case 1: return 1;  // COL0
	case 2: return 2;  // COL1
	case 3: return 5;  // FOGC (dst_reg5.x)
	case 4: return 7;  // TEX0
	case 5: return 8;  // TEX1
	case 6: return 9;  // TEX2
	case 7: return 10; // TEX3
	case 8: return 11; // TEX4
	case 9: return 12; // TEX5
	case 10: return 13; // TEX6
	case 11: return 14; // TEX7
	case 12: return 15; // TEX8
	case 13: return 6; // TEX9
	default: return kNoVertexRegister; // SSA
	}
}

} // namespace cellforge::rsx
