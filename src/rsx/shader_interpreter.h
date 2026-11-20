#pragma once

#include "fragment_program_decoder.h"
#include "texture.h"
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

// Executes the bounded vertex subset used by the captured basic-triangle and
// dbgfont programs (MOV, MUL, MAD, DP4, FRC, FLR, scalar NOP). Inputs and
// constants are already converted to the float4 values visible to the shader.
VertexShaderResult execute_vertex_program(const VertexProgramDecodeResult& program,
                                          const VertexShaderInputs& inputs);

struct FragmentTextureBinding
{
	const UploadedTexture* texture = nullptr;
	TextureSamplerState sampler{};
};

struct FragmentShaderInputs
{
	// Register values supplied by the caller. Float16 registers must already be
	// converted to float4; the interpreter does not infer how guest attributes
	// initialized temporaries.
	std::array<ShaderVec4, 64> temporaries{};
	std::bitset<64> temporaries_valid{};
	std::array<ShaderVec4, 15> attributes{};
	std::bitset<15> attributes_valid{};
	// Samplers for TEX instructions, indexed by the instruction's texture unit.
	// A null texture makes TEX fail rather than silently returning zero.
	std::array<FragmentTextureBinding, 16> textures{};
};

struct FragmentShaderResult
{
	bool valid = false;
	// Float32 register bank. Writes with the fp16 destination flag target the
	// separate half bank below; the interpreter models the bank selection and
	// stores half values at float precision.
	std::array<ShaderVec4, 64> registers{};
	std::array<ShaderVec4, 64> half_registers{};
	std::bitset<64> registers_written{};
	std::bitset<64> half_registers_written{};
	bool color_valid = false;
	ShaderVec4 color{};
	std::vector<std::string> errors;
};

// Executes the bounded fragment subset used by the captured samples (MOV, TEX,
// FENCB). A temporary source such as the captured R/H50 must be supplied
// explicitly. TEX reads a coordinate from its input attribute and samples the
// binding for its texture unit.
FragmentShaderResult execute_fragment_program(const FragmentProgramDecodeResult& program,
                                              const FragmentShaderInputs& inputs);

// Maps a fragment input attribute (RPCS3 rsx_fp_input_attr_regs: WPOS, COL0,
// COL1, FOGC, TEX0..TEX9, SSA) to the vertex output register that carries it
// (RPCS3's GLVertexProgram reg_table). Returns 0xFFFFFFFF for SSA, which has no
// vertex output register.
u32 fragment_attribute_vertex_register(u32 attribute);

} // namespace cellforge::rsx
