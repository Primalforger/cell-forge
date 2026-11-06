#include "shader_interpreter.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace cellforge::rsx {
namespace {

constexpr u32 kMaxInstructions = 4096;

ShaderVec4 swizzle(const ShaderVec4& value, const std::array<u8, 4>& selectors)
{
	return {value[selectors[0]], value[selectors[1]], value[selectors[2]], value[selectors[3]]};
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
                          ShaderVec4& value, std::string& error)
{
	ShaderVec4 raw{};
	switch (source.type)
	{
	case FragmentRegisterType::temporary:
		if (!source.index_valid || source.index >= inputs.temporaries.size() ||
		    !inputs.temporaries_valid.test(source.index))
		{
			error = "fragment temporary source was not supplied";
			return false;
		}
		raw = inputs.temporaries[source.index];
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
		error = "fragment constant source indexing is not implemented";
		return false;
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
		    instruction.vector_opcode != 1 && instruction.vector_opcode != 7))
		{
			out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) +
			                        " uses unsupported vector opcode " + instruction.vector_name);
			return out;
		}
		if (!instruction.scalar_supported || instruction.scalar_opcode != 0)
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
		if (instruction.vector_opcode == 0) continue;

		ShaderVec4 source0{};
		std::string source_error;
		if (!read_vertex_source(instruction.sources[0], inputs, out, source0, source_error))
		{
			out.errors.emplace_back("vertex instruction " + std::to_string(instruction.index) + ": " + source_error);
			return out;
		}
		ShaderVec4 value = source0;
		if (instruction.vector_opcode == 7)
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
		if (!instruction.known_opcode || instruction.opcode != 1)
		{
			out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) +
			                        " uses unsupported opcode " + instruction.opcode_name);
			return out;
		}
		if (instruction.conditional || instruction.has_constant_slot || instruction.set_condition ||
		    instruction.fp16_destination || instruction.saturate)
		{
			out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) +
			                        " uses an unsupported condition, constant slot, or destination modifier");
			return out;
		}
		if (instruction.no_destination) continue;

		ShaderVec4 value{};
		std::string source_error;
		if (!read_fragment_source(instruction.sources[0], inputs, value, source_error))
		{
			out.errors.emplace_back("fragment slot " + std::to_string(instruction.slot) + ": " + source_error);
			return out;
		}
		if (instruction.destination >= out.registers.size())
		{
			out.errors.emplace_back("fragment destination is outside the modeled register bank");
			return out;
		}
		for (u32 component = 0; component < 4; ++component)
		{
			if ((instruction.write_mask & (1u << component)) != 0)
			{
				out.registers[instruction.destination][component] = value[component];
			}
		}
		out.registers_written.set(instruction.destination);
		if (instruction.destination == 0 && instruction.write_mask != 0)
		{
			out.color = out.registers[0];
			out.color_valid = true;
		}
		if (instruction.end) break;
	}
	out.valid = true;
	return out;
}

} // namespace cellforge::rsx
