#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "fragment_program_decoder.h"
#include "shader_interpreter.h"
#include "vertex_program_decoder.h"

using namespace cellforge::rsx;

namespace {

// Captured from captures/rsx/gs_gcm_basic_triangle_first_draw.json. The
// expected opcode values and packed fields are defined by RPCS3's
// RSXVertexProgram.h and VertexProgramDecompiler.cpp.
constexpr std::array<u32, 20> kCapturedVertexProgram{
	0x401f9c6c, 0x0040030d, 0x8106c083, 0x6041ff84,
	0x401f9c6c, 0x01d0300d, 0x8106c0c3, 0x60403f80,
	0x401f9c6c, 0x01d0200d, 0x8106c0c3, 0x60405f80,
	0x401f9c6c, 0x01d0100d, 0x8106c0c3, 0x60409f80,
	0x401f9c6c, 0x01d0000d, 0x8106c0c3, 0x60411f81,
};

// The real fragment instruction is little-endian in guest memory. Opcode
// names and opcode field positions follow RPCS3's FPOpcodes.h and
// FragmentProgramDecompiler.cpp.
constexpr std::array<u8, 16> kCapturedFragmentProgram{
	0x3e, 0x01, 0x01, 0x00, 0xc8, 0x01, 0x1c, 0x9d,
	0xc8, 0x00, 0x00, 0x01, 0xc8, 0x00, 0x3f, 0xe1,
};

u32 read_le(const u8* bytes)
{
	return u32(bytes[0]) | (u32(bytes[1]) << 8) | (u32(bytes[2]) << 16) | (u32(bytes[3]) << 24);
}

void write_le(u8* bytes, u32 value)
{
	bytes[0] = static_cast<u8>(value);
	bytes[1] = static_cast<u8>(value >> 8);
	bytes[2] = static_cast<u8>(value >> 16);
	bytes[3] = static_cast<u8>(value >> 24);
}

u32 decode_opdest(u32 word)
{
	return ((word & 0x00ff00ffu) << 8) | ((word & 0xff00ff00u) >> 8);
}

TEST(RsxShaderDecoderFixtures, CapturedVertexProgramDecodesAllFiveInstructions)
{
	const auto decoded = decode_vertex_program(kCapturedVertexProgram);
	ASSERT_TRUE(decoded.valid) << vertex_program_ir_json(decoded);
	ASSERT_EQ(decoded.instructions.size(), 5u);
	EXPECT_EQ(decoded.instructions[0].vector_name, "MOV");
	EXPECT_EQ(decoded.instructions[0].sources[0].type, VertexRegisterType::input);
	EXPECT_EQ(decoded.instructions[0].sources[0].index, 3u);
	EXPECT_EQ(decoded.instructions[0].vector_write_mask, 0x0fu);
	EXPECT_EQ(decoded.instructions[1].vector_name, "DP4");
	EXPECT_EQ(decoded.instructions[1].sources[1].type, VertexRegisterType::constant);
	EXPECT_EQ(decoded.instructions[1].sources[1].index, 259u);
	EXPECT_EQ(decoded.instructions[1].vector_write_mask, 0x8u);
	EXPECT_EQ(decoded.instructions[2].vector_write_mask, 0x4u);
	EXPECT_EQ(decoded.instructions[3].vector_write_mask, 0x2u);
	EXPECT_EQ(decoded.instructions[4].sources[1].index, 256u);
	EXPECT_EQ(decoded.instructions[4].vector_write_mask, 0x1u);
	EXPECT_TRUE(decoded.instructions[4].end);
	EXPECT_TRUE(decoded.errors.empty());
}

TEST(RsxShaderDecoderFixtures, VertexUnsupportedOpcodeAndMalformedProgramAreReported)
{
	auto unsupported = kCapturedVertexProgram;
	unsupported[1] = (unsupported[1] & ~(0x1fu << 22)) | (0x18u << 22);
	const auto unsupported_result = decode_vertex_program(unsupported);
	EXPECT_FALSE(unsupported_result.valid);
	EXPECT_FALSE(unsupported_result.instructions[0].vector_supported);
	EXPECT_EQ(unsupported_result.instructions[0].vector_name, "UNSUPPORTED");
	EXPECT_FALSE(unsupported_result.errors.empty());

	const auto bad_length = decode_vertex_program(std::span<const u32>(kCapturedVertexProgram.data(), 3));
	EXPECT_FALSE(bad_length.valid);
	EXPECT_TRUE(bad_length.instructions.empty());
	EXPECT_EQ(bad_length.errors[0], "vertex program word count must be a non-zero multiple of four");

	auto missing_end = kCapturedVertexProgram;
	missing_end.back() &= ~1u;
	const auto missing_end_result = decode_vertex_program(missing_end);
	EXPECT_FALSE(missing_end_result.valid);
	EXPECT_NE(missing_end_result.errors.back().find("END bit"), std::string::npos);
}

TEST(RsxShaderDecoderFixtures, CapturedFragmentInstructionDecodesAsColorMove)
{
	const auto decoded = decode_fragment_program(kCapturedFragmentProgram, 0x02000440);
	ASSERT_TRUE(decoded.valid) << fragment_program_ir_json(decoded);
	ASSERT_EQ(decoded.instructions.size(), 1u);
	EXPECT_EQ(decoded.instructions[0].opcode_name, "MOV");
	EXPECT_EQ(decoded.instructions[0].category, "arithmetic");
	EXPECT_EQ(decoded.instructions[0].destination, 0u);
	EXPECT_EQ(decoded.instructions[0].write_mask, 0x0fu);
	EXPECT_EQ(decoded.instructions[0].input_attribute, 1u);
	ASSERT_EQ(decoded.instructions[0].sources[0].type, FragmentRegisterType::input);
	EXPECT_EQ(decoded.instructions[0].sources[0].index, 1u);
	EXPECT_EQ(decoded.instructions[0].sources[0].swizzle, (std::array<u8, 4>{0, 1, 2, 3}));
	EXPECT_TRUE(decoded.instructions[0].end);
	EXPECT_TRUE(decoded.writes_color);
	EXPECT_FALSE(decoded.uses_texture);
	EXPECT_FALSE(decoded.uses_control_flow);
}

TEST(RsxShaderDecoderFixtures, FragmentConstantSlotAndUnsupportedOpcodeArePreserved)
{
	std::array<u8, 32> with_constant{};
	std::copy(kCapturedFragmentProgram.begin(), kCapturedFragmentProgram.end(), with_constant.begin());
	write_le(with_constant.data() + 4, 0x202u); // source type constant, triggering RPCS3's constant-slot rule
	constexpr std::array<u32, 4> constant_words{0x3f800000, 0xbf800000, 0x40000000, 0x00000000};
	for (u32 i = 0; i < constant_words.size(); ++i)
	{
		write_le(with_constant.data() + 16 + i * 4, constant_words[i]);
	}
	const auto constant_result = decode_fragment_program(with_constant, 0x02000440);
	ASSERT_TRUE(constant_result.valid) << fragment_program_ir_json(constant_result);
	ASSERT_EQ(constant_result.instructions.size(), 1u);
	EXPECT_TRUE(constant_result.instructions[0].has_constant_slot);
	EXPECT_EQ(constant_result.instructions[0].constant_words, constant_words);

	auto unsupported = kCapturedFragmentProgram;
	const u32 decoded_dest = decode_opdest(read_le(unsupported.data()));
	const u32 unsupported_dest = (decoded_dest & ~(0x3fu << 24)) | (0x30u << 24);
	write_le(unsupported.data(), decode_opdest(unsupported_dest));
	const auto unsupported_result = decode_fragment_program(unsupported, 0x02000440);
	EXPECT_FALSE(unsupported_result.valid);
	EXPECT_FALSE(unsupported_result.instructions[0].known_opcode);
	EXPECT_EQ(unsupported_result.instructions[0].opcode_name, "UNSUPPORTED");
	EXPECT_FALSE(unsupported_result.errors.empty());
}

TEST(RsxShaderDecoderFixtures, FragmentMalformedLengthAndMissingEndAreReported)
{
	const auto bad_length = decode_fragment_program(
	    std::span<const u8>(kCapturedFragmentProgram.data(), 15), 0x02000440);
	EXPECT_FALSE(bad_length.valid);
	EXPECT_TRUE(bad_length.instructions.empty());

	auto missing_end = kCapturedFragmentProgram;
	const u32 decoded_dest = decode_opdest(read_le(missing_end.data()));
	write_le(missing_end.data(), decode_opdest(decoded_dest & ~1u));
	const auto missing_end_result = decode_fragment_program(missing_end, 0x02000440);
	EXPECT_FALSE(missing_end_result.valid);
	EXPECT_NE(missing_end_result.errors.back().find("END bit"), std::string::npos);
}

TEST(RsxShaderInterpreter, CapturedVertexProgramTransformsPositionAndCopiesDiffuseInput)
{
	const auto decoded = decode_vertex_program(kCapturedVertexProgram);
	ASSERT_TRUE(decoded.valid);
	VertexShaderInputs inputs;
	inputs.attributes[0] = {1.f, 2.f, 3.f, 4.f};
	inputs.attributes_valid.set(0);
	inputs.attributes[3] = {0.2f, 0.4f, 0.6f, 1.f};
	inputs.attributes_valid.set(3);
	auto set_constant = [&](u32 index, std::array<u32, 4> words)
	{
		for (u32 component = 0; component < 4; ++component)
		{
			inputs.constants[index][component] = std::bit_cast<float>(words[component]);
		}
		inputs.constants_valid.set(index);
	};
	set_constant(256, {0x3f100000, 0, 0, 0});
	set_constant(257, {0, 0x3f800000, 0, 0});
	set_constant(258, {0, 0, 0xbf80068e, 0x400009d5});
	set_constant(259, {0, 0, 0xbf800000, 0x40800000});

	const auto result = execute_vertex_program(decoded, inputs);
	ASSERT_TRUE(result.valid) << (result.errors.empty() ? "" : result.errors[0]);
	ASSERT_TRUE(result.outputs_written.test(0));
	ASSERT_TRUE(result.outputs_written.test(1));
	EXPECT_NEAR(result.outputs[0][0], 0.5625f, 1e-6f);
	EXPECT_NEAR(result.outputs[0][1], 2.f, 1e-6f);
	EXPECT_NEAR(result.outputs[0][2], 5.0018f, 1e-4f);
	EXPECT_NEAR(result.outputs[0][3], 13.f, 1e-6f);
	EXPECT_EQ(result.outputs[1], inputs.attributes[3]);

	inputs.attributes[0] = {-1.f, -1.f, -1.f, 1.f};
	const auto captured_vertex = execute_vertex_program(decoded, inputs);
	ASSERT_TRUE(captured_vertex.valid);
	ASSERT_TRUE(captured_vertex.outputs_written.test(0));
	EXPECT_NEAR(captured_vertex.outputs[0][0], -0.5625f, 1e-6f);
	EXPECT_NEAR(captured_vertex.outputs[0][1], -1.f, 1e-6f);
	EXPECT_NEAR(captured_vertex.outputs[0][2], 3.0008f, 1e-4f);
	EXPECT_NEAR(captured_vertex.outputs[0][3], 5.f, 1e-6f);
	EXPECT_GT(captured_vertex.outputs[0][3], 0.f);
}

TEST(RsxShaderInterpreter, CapturedFragmentMoveRequiresExplicitColorInput)
{
	const auto decoded = decode_fragment_program(kCapturedFragmentProgram, 0x02000440);
	ASSERT_TRUE(decoded.valid);
	FragmentShaderInputs inputs;
	inputs.attributes[1] = {0.25f, 0.5f, 0.75f, 1.f};
	inputs.attributes_valid.set(1);

	const auto result = execute_fragment_program(decoded, inputs);
	ASSERT_TRUE(result.valid) << (result.errors.empty() ? "" : result.errors[0]);
	ASSERT_TRUE(result.color_valid);
	EXPECT_EQ(result.color, (ShaderVec4{0.25f, 0.5f, 0.75f, 1.f}));

	inputs.attributes_valid.reset(1);
	const auto missing_source = execute_fragment_program(decoded, inputs);
	EXPECT_FALSE(missing_source.valid);
	EXPECT_NE(missing_source.errors[0].find("fragment input attribute was not supplied"), std::string::npos);
}

TEST(RsxShaderInterpreter, UnsupportedOperationsAreReportedWithoutOutput)
{
	auto vertex = decode_vertex_program(kCapturedVertexProgram);
	ASSERT_TRUE(vertex.valid);
	vertex.instructions[1].vector_opcode = 3;
	vertex.instructions[1].vector_name = "ADD";
	VertexShaderInputs vertex_inputs;
	vertex_inputs.attributes_valid.set(3);
	const auto vertex_result = execute_vertex_program(vertex, vertex_inputs);
	EXPECT_FALSE(vertex_result.valid);
	EXPECT_NE(vertex_result.errors[0].find("unsupported vector opcode"), std::string::npos);

	auto fragment = decode_fragment_program(kCapturedFragmentProgram, 0x02000440);
	ASSERT_TRUE(fragment.valid);
	fragment.instructions[0].opcode = 3;
	fragment.instructions[0].opcode_name = "ADD";
	fragment.instructions[0].known_opcode = true;
	FragmentShaderInputs fragment_inputs;
	const auto fragment_result = execute_fragment_program(fragment, fragment_inputs);
	EXPECT_FALSE(fragment_result.valid);
	EXPECT_FALSE(fragment_result.color_valid);
	EXPECT_NE(fragment_result.errors[0].find("unsupported opcode"), std::string::npos);
}

} // namespace
