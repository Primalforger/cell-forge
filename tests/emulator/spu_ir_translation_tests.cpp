#include "../../src/accelerator/ir/spu_ir_translation.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

std::vector<spu::u32> vector_add_words()
{
	return {
	    0x41000083u,
	    0x41800103u,
	    0x41000804u,
	    0x41801004u,
	    0x18010185u,
	    7u,
	};
}

std::vector<spu::u32> loop_words()
{
	return {
	    0x40800003u,
	    0x40800204u,
	    0x40800086u,
	    0x1c00c183u,
	    0x08010304u,
	    0x4c000205u,
	    0x217ffe85u,
	    42u,
	};
}

}

TEST(SpuIrTranslation, TranslatesCanonicalVectorAddProgram)
{
	const std::vector<spu::u32> words = vector_add_words();
	const SpuIrTranslation translation = translate_spu_ir(words);
	EXPECT_TRUE(translation.valid);
	EXPECT_TRUE(translation.reason.empty());
	EXPECT_TRUE(spu_ir_is_safe_subset(translation));
	EXPECT_EQ(translation.load_address, 0x10000u);
	EXPECT_EQ(translation.program_word_count, 6u);
	EXPECT_NE(translation.program_digest, 0u);
	EXPECT_EQ(translation.branch_count, 0u);
	EXPECT_EQ(translation.sync_count, 0u);
	EXPECT_TRUE(translation.has_stop);
	EXPECT_EQ(translation.stop_signal, 7u);
	EXPECT_EQ(translation.max_steps, kSpuIrMaxSteps);
	ASSERT_EQ(translation.instructions.size(), 6u);
	EXPECT_EQ(translation.instructions[0].op, SpuIrOp::load_immediate_word);
	EXPECT_EQ(translation.instructions[1].op, SpuIrOp::load_immediate_word);
	EXPECT_EQ(translation.instructions[2].op, SpuIrOp::load_immediate_word);
	EXPECT_EQ(translation.instructions[3].op, SpuIrOp::load_immediate_word);
	EXPECT_EQ(translation.instructions[4].op, SpuIrOp::add_word);
	EXPECT_EQ(translation.instructions[5].op, SpuIrOp::stop);
	EXPECT_EQ(translation.instructions[0].source_pc, 0x10000u);
	EXPECT_EQ(translation.instructions[5].source_pc, 0x10014u);
	EXPECT_EQ(translation, translate_spu_ir(words));
}

TEST(SpuIrTranslation, TranslatesLoopBranchAndSynchronizationPrograms)
{
	const SpuIrTranslation loop = translate_spu_ir(loop_words());
	EXPECT_TRUE(loop.valid);
	EXPECT_EQ(loop.branch_count, 1u);
	EXPECT_EQ(loop.sync_count, 0u);
	ASSERT_EQ(loop.instructions.size(), 8u);
	EXPECT_EQ(loop.instructions[1].op, SpuIrOp::load_immediate_word);
	EXPECT_EQ(loop.instructions[2].op, SpuIrOp::load_immediate_word);
	EXPECT_EQ(loop.instructions[3].op, SpuIrOp::add_immediate_word);
	EXPECT_EQ(loop.instructions[4].op, SpuIrOp::subtract_word);
	EXPECT_EQ(loop.instructions[5].op, SpuIrOp::compare_greater_than_immediate);
	EXPECT_EQ(loop.instructions[6].op, SpuIrOp::branch_if_non_zero);
	EXPECT_EQ(loop.instructions[6].branch_target_index, 3u);

	const std::vector<spu::u32> zero_branch_words = {0x20000005u, 42u};
	const SpuIrTranslation zero_branch = translate_spu_ir(zero_branch_words);
	EXPECT_TRUE(zero_branch.valid);
	EXPECT_EQ(zero_branch.branch_count, 1u);
	ASSERT_EQ(zero_branch.instructions.size(), 2u);
	EXPECT_EQ(zero_branch.instructions[0].op, SpuIrOp::branch_if_zero);
	EXPECT_EQ(zero_branch.instructions[0].branch_target_index, 0u);

	const std::vector<spu::u32> sync_words = {
	    0x40800003u,
	    0x00400000u,
	    0x00600000u,
	    42u,
	};
	const SpuIrTranslation sync = translate_spu_ir(sync_words);
	EXPECT_TRUE(sync.valid);
	EXPECT_EQ(sync.sync_count, 2u);
	ASSERT_EQ(sync.instructions.size(), 4u);
	EXPECT_EQ(sync.instructions[1].op, SpuIrOp::synchronize);
	EXPECT_EQ(sync.instructions[2].op, SpuIrOp::data_synchronization);
}

TEST(SpuIrTranslation, PreservesMultiplyAddOperands)
{
	const spu::u32 mpyaword = 0xc0e10186u;
	const spu::SpuInstruction decoded = spu::spu_decode(mpyaword);
	const std::vector<spu::u32> words = {mpyaword, 5u};
	const SpuIrTranslation translation = translate_spu_ir(words, 0x20000);
	EXPECT_TRUE(translation.valid);
	ASSERT_EQ(translation.instructions.size(), 2u);
	EXPECT_EQ(translation.instructions[0].op, SpuIrOp::multiply_add_low);
	EXPECT_EQ(translation.instructions[0].source_word, mpyaword);
	EXPECT_EQ(translation.instructions[0].source_pc, 0x20000u);
	EXPECT_EQ(translation.instructions[0].rt, decoded.rt);
	EXPECT_EQ(translation.instructions[0].ra, decoded.ra);
	EXPECT_EQ(translation.instructions[0].rb, decoded.rb);
	EXPECT_EQ(translation.instructions[0].rt4, decoded.rt4);
	EXPECT_EQ(translation.stop_signal, 5u);
}

TEST(SpuIrTranslation, RejectsUnsupportedAndMalformedPrograms)
{
	EXPECT_EQ(translate_spu_ir({}).reason, "empty_program");

	const std::vector<spu::u32> too_many(kSpuIrMaxProgramWords + 1u, 7u);
	EXPECT_EQ(translate_spu_ir(too_many).reason, "program_too_large");
	EXPECT_EQ(translate_spu_ir(vector_add_words(), 0x10002).reason,
	          "misaligned_load_address");
	EXPECT_EQ(translate_spu_ir({0x00d00000u, 7u}).reason, "unsupported_opcode");
	EXPECT_EQ(translate_spu_ir({0x40800003u}).reason, "missing_stop");
	EXPECT_EQ(translate_spu_ir({7u, 0x40800003u}).reason, "stop_not_terminal");
	EXPECT_EQ(translate_spu_ir(vector_add_words(), kSpuIrLocalStoreSize).reason,
	          "program_outside_local_store");

	std::vector<spu::u32> bad_branch = loop_words();
	bad_branch[6] = 0x217f0085u;
	EXPECT_EQ(translate_spu_ir(bad_branch).reason, "branch_outside_program");
}

TEST(SpuIrTranslation, JsonIsStableAndBounded)
{
	const SpuIrTranslation translation = translate_spu_ir(vector_add_words());
	const std::string json = to_spu_ir_translation_json(translation);
	EXPECT_EQ(json, to_spu_ir_translation_json(translation));
	EXPECT_EQ(json, to_spu_ir_translation_json(translate_spu_ir(vector_add_words())));

	const char* expected[] = {
	    "\"schema\":1", "\"valid\":true", "\"reason\"", "\"load_address\"",
	    "\"program_word_count\"", "\"program_digest\"", "\"branch_count\"",
	    "\"sync_count\"", "\"has_stop\":true", "\"stop_signal\":7",
	    "\"max_steps\"", "\"instructions\"", "\"op\":\"stop\"",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",   "\"us\"",     "\"ms\"",       "\"hz\"",
	    "\"fps\"",  "\"gpu\"",  "\"vulkan\"", "\"cuda\"",     "\"host\"",
	    "\"latency\"", "\"speedup\"", "\"utilization\"", "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
