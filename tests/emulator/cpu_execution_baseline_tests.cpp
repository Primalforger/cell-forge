#include "../../src/accelerator/baseline/cpu_execution_baseline.h"

#include "../spu/test_helpers.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

cellforge::CpuBaselineWorkload halt_workload()
{
	using cellforge::spu::SpuOpcode;
	using cellforge::spu::testutil::enc3;
	using cellforge::spu::testutil::enc_ri16;
	using cellforge::spu::testutil::enc_rri;

	cellforge::CpuBaselineWorkload workload;
	workload.label = "halt";
	workload.load_address = 0x10000;
	workload.words = {
	    enc_ri16(SpuOpcode::IL, 3, 0x1234),
	    enc_rri(SpuOpcode::AI, 4, 3, 16, 10),
	    enc3(SpuOpcode::A, 5, 4, 3),
	    0x0007u,
	};
	workload.max_steps = 16;
	return workload;
}

cellforge::CpuBaselineWorkload nonhalt_workload()
{
	using cellforge::spu::SpuOpcode;
	using cellforge::spu::testutil::enc_ri16;

	cellforge::CpuBaselineWorkload workload;
	workload.label = "nonhalt";
	workload.load_address = 0x10000;
	workload.words = {
	    enc_ri16(SpuOpcode::IL, 3, 0x1000),
	    enc_ri16(SpuOpcode::IL, 4, 0x2000),
	    enc_ri16(SpuOpcode::IL, 5, 0x3000),
	    enc_ri16(SpuOpcode::IL, 6, 0x4000),
	};
	workload.max_steps = 3;
	return workload;
}

bool contains(const std::string& text, const std::string& value)
{
	return text.find(value) != std::string::npos;
}

void expect_invalid(const cellforge::CpuBaselineWorkload& workload)
{
	const auto interpreter = cellforge::run_cpu_baseline(
	    workload, cellforge::CpuBaselineBackend::interpreter);
	const auto jit = cellforge::run_cpu_baseline(
	    workload, cellforge::CpuBaselineBackend::jit);
	for (const auto* sample : {&interpreter, &jit}) {
		EXPECT_FALSE(sample->valid);
		EXPECT_EQ(sample->steps, 0u);
		EXPECT_EQ(sample->program_digest, 0u);
		EXPECT_EQ(sample->register_digest, 0u);
		EXPECT_EQ(sample->local_store_digest, 0u);
	}

	const auto pair = cellforge::run_cpu_baseline_pair(workload);
	EXPECT_FALSE(pair.valid);
	EXPECT_FALSE(pair.match);
	EXPECT_EQ(pair.program_digest, 0u);
}

}

TEST(CpuBaseline, RunsBothBackendsOnOneWorkload)
{
	const auto workload = halt_workload();
	const auto pair = cellforge::run_cpu_baseline_pair(workload);
	ASSERT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	for (const auto* sample : {&pair.interpreter, &pair.jit}) {
		EXPECT_TRUE(sample->valid);
		EXPECT_TRUE(sample->halted);
		EXPECT_FALSE(sample->illegal);
		EXPECT_FALSE(sample->step_limit);
		EXPECT_EQ(sample->steps, 4u);
		EXPECT_EQ(sample->signal, 7u);
		EXPECT_NE(sample->program_digest, 0u);
		EXPECT_NE(sample->register_digest, 0u);
		EXPECT_NE(sample->local_store_digest, 0u);
	}
}

TEST(CpuBaseline, SamplesMatchAcrossBackends)
{
	const auto pair = cellforge::run_cpu_baseline_pair(halt_workload());
	ASSERT_TRUE(pair.valid);
	EXPECT_TRUE(cellforge::cpu_baseline_samples_equal(pair.interpreter, pair.jit));

	auto left = pair.interpreter;
	auto right = pair.jit;
	left.backend = "changed";
	EXPECT_TRUE(cellforge::cpu_baseline_samples_equal(left, right));
	right.local_store_digest ^= 1u;
	EXPECT_FALSE(cellforge::cpu_baseline_samples_equal(left, right));

	right = pair.jit;
	right.steps += 1;
	EXPECT_FALSE(cellforge::cpu_baseline_samples_equal(left, right));
}

TEST(CpuBaseline, StepLimitIsDeterministicWithoutHalt)
{
	const auto pair = cellforge::run_cpu_baseline_pair(nonhalt_workload());
	ASSERT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	for (const auto* sample : {&pair.interpreter, &pair.jit}) {
		EXPECT_TRUE(sample->step_limit);
		EXPECT_FALSE(sample->halted);
		EXPECT_EQ(sample->steps, 3u);
		EXPECT_EQ(sample->pc, pair.interpreter.pc);
		EXPECT_EQ(sample->status, pair.interpreter.status);
		EXPECT_EQ(sample->npc, pair.interpreter.npc);
	}
}

TEST(CpuBaseline, JsonIsStableAndHostTimingFree)
{
	const auto pair = cellforge::run_cpu_baseline_pair(halt_workload());
	ASSERT_TRUE(pair.valid);
	const std::string first = cellforge::to_cpu_baseline_pair_json(pair);
	EXPECT_EQ(first, cellforge::to_cpu_baseline_pair_json(pair));
	EXPECT_TRUE(contains(first, "cpu_interpreter"));
	EXPECT_TRUE(contains(first, "cpu_jit"));
	EXPECT_TRUE(contains(first, "\"steps\""));
	EXPECT_TRUE(contains(first, "\"register_digest\""));
	EXPECT_TRUE(contains(first, "\"local_store_digest\""));

	for (const char* forbidden : {"\"time\"", "\"ns\"", "\"us\"", "\"hz\"",
	                              "\"utilization\"", "\"wall\"", "\"gpu\"",
	                              "\"vulkan\"", "\"cuda\""}) {
		EXPECT_FALSE(contains(first, forbidden)) << forbidden;
	}
}

TEST(CpuBaseline, RejectsInvalidWorkload)
{
	auto workload = halt_workload();
	workload.label.clear();
	expect_invalid(workload);

	workload = halt_workload();
	workload.words.clear();
	expect_invalid(workload);

	workload = halt_workload();
	workload.max_steps = 0;
	expect_invalid(workload);

	workload = halt_workload();
	workload.load_address = 0x10001;
	expect_invalid(workload);

	workload = halt_workload();
	workload.load_address = cellforge::spu::spu_ls_size;
	expect_invalid(workload);

	workload = halt_workload();
	workload.load_address = cellforge::spu::spu_ls_size - 4;
	workload.words.push_back(0x0007u);
	expect_invalid(workload);
}
