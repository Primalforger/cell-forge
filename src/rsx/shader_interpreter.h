#pragma once

#include "fragment_program_decoder.h"
#include "vertex_program_decoder.h"

#include <array>
#include <bitset>
#include <string>
#include <vector>

namespace cellforge::rsx {

using ShaderVec4 = std::array<float, 4>;

struct VertexShaderInputs
{
	std::array<ShaderVec4, 16> attributes{};
	std::bitset<16> attributes_valid{};
	std::array<ShaderVec4, 468> constants{};
	std::bitset<468> constants_valid{};
};

struct VertexShaderResult
{
	bool valid = false;
	std::array<ShaderVec4, 64> temporaries{};
	std::array<ShaderVec4, 16> outputs{};
	std::bitset<64> temporaries_written{};
	std::bitset<16> outputs_written{};
	std::vector<std::string> errors;
};

// Executes the bounded vertex subset used by the captured basic-triangle
// program (MOV, DP4, scalar NOP). Inputs and constants are already converted
// to the float4 values visible to the shader.
VertexShaderResult execute_vertex_program(const VertexProgramDecodeResult& program,
                                          const VertexShaderInputs& inputs);

struct FragmentShaderInputs
{
	// Register values supplied by the caller. Float16 registers must already be
	// converted to float4; the interpreter does not infer how guest attributes
	// initialized temporaries.
	std::array<ShaderVec4, 64> temporaries{};
	std::bitset<64> temporaries_valid{};
	std::array<ShaderVec4, 15> attributes{};
	std::bitset<15> attributes_valid{};
};

struct FragmentShaderResult
{
	bool valid = false;
	std::array<ShaderVec4, 64> registers{};
	std::bitset<64> registers_written{};
	bool color_valid = false;
	ShaderVec4 color{};
	std::vector<std::string> errors;
};

// Executes the bounded fragment subset used by the captured sample (MOV).
// A temporary source such as the captured R/H50 must be supplied explicitly.
FragmentShaderResult execute_fragment_program(const FragmentProgramDecodeResult& program,
                                              const FragmentShaderInputs& inputs);

} // namespace cellforge::rsx
