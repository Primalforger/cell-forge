#include "../../src/accelerator/benchmark/spu_loop_benchmark.h"

#include "../spu/test_helpers.h"

#include <gtest/gtest.h>

#include <string>

using namespace cellforge;
using cellforge::spu::SpuOpcode;
using cellforge::spu::SpuRunResult;
using cellforge::spu::SpuState;
using cellforge::spu::spu_decode;
using cellforge::spu::spu_run;
using cellforge::spu::testutil::enc3;
using cellforge::spu::testutil::enc_ri16;
using cellforge::spu::testutil::enc_rri;

TEST(SpuLoopBenchmark, CanonicalProgramMatchesAcrossCpuBaselines)
{
	const CpuBaselineWorkload workload = make_spu_loop_cpu_workload();
	EXPECT_EQ(workload.label, kSpuLoopWorkloadLabel);
	EXPECT_EQ(workload.words.size(), static_cast<std::size_t>(kSpuLoopProgramWordCount));
	EXPECT_EQ(workload.max_steps, kSpuLoopMaxSteps);

	const spu::u32 expected[] = {
	    0x40800003u,
	    0x40800204u,
	    0x40800086u,
	    0x1c00c183u,
	    0x08010304u,
	    0x4c000205u,
	    0x217ffe85u,
	    kSpuLoopStopSignal,
	};
	ASSERT_EQ(workload.words.size(), sizeof(expected) / sizeof(expected[0]));
	for (std::size_t i = 0; i < workload.words.size(); ++i)
	{
		EXPECT_EQ(workload.words[i], expected[i]) << i;
	}

	EXPECT_EQ(workload.words[0], enc_ri16(SpuOpcode::IL, 3, 0x0000));
	EXPECT_EQ(workload.words[1], enc_ri16(SpuOpcode::IL, 4, 0x0004));
	EXPECT_EQ(workload.words[2], enc_ri16(SpuOpcode::IL, 6, 0x0001));
	EXPECT_EQ(workload.words[3], enc_rri(SpuOpcode::AI, 3, 3, 3, 10));
	EXPECT_EQ(workload.words[4], enc3(SpuOpcode::SF, 4, 6, 4));
	EXPECT_EQ(workload.words[5], enc_rri(SpuOpcode::CGTI, 5, 4, 0, 10));
	EXPECT_EQ(workload.words[6], enc_ri16(SpuOpcode::BRNZ, 5, 0xfffd));

	EXPECT_EQ(spu_decode(workload.words[0]).op, SpuOpcode::IL);
	EXPECT_EQ(spu_decode(workload.words[0]).rt, 3u);
	EXPECT_EQ(spu_decode(workload.words[3]).op, SpuOpcode::AI);
	EXPECT_EQ(spu_decode(workload.words[3]).rt, 3u);
	EXPECT_EQ(spu_decode(workload.words[3]).ra, 3u);
	EXPECT_EQ(spu_decode(workload.words[4]).op, SpuOpcode::SF);
	EXPECT_EQ(spu_decode(workload.words[4]).rt, 4u);
	EXPECT_EQ(spu_decode(workload.words[4]).ra, 6u);
	EXPECT_EQ(spu_decode(workload.words[4]).rb, 4u);
	EXPECT_EQ(spu_decode(workload.words[5]).op, SpuOpcode::CGTI);
	EXPECT_EQ(spu_decode(workload.words[5]).rt, 5u);
	EXPECT_EQ(spu_decode(workload.words[5]).ra, 4u);
	EXPECT_EQ(spu_decode(workload.words[6]).op, SpuOpcode::BRNZ);
	EXPECT_EQ(spu_decode(workload.words[6]).rt, 5u);
	EXPECT_EQ(spu_decode(workload.words[7]).op, SpuOpcode::STOP);

	SpuState state;
	state.clear();
	for (std::size_t i = 0; i < workload.words.size(); ++i)
	{
		state.ls.write_word(workload.load_address + static_cast<spu::u32>(i * 4),
		                    workload.words[i]);
	}
	state.pc = workload.load_address;
	const SpuRunResult result = spu_run(state, workload.max_steps);
	EXPECT_TRUE(result.halted);
	EXPECT_FALSE(result.illegal);
	EXPECT_FALSE(result.memory_fault);
	EXPECT_FALSE(result.step_limit);
	EXPECT_EQ(result.steps, kSpuLoopExpectedSteps);
	EXPECT_EQ(result.signal, kSpuLoopStopSignal);
	EXPECT_EQ(state.r[3].u32(0), 12u);
	EXPECT_EQ(state.r[4].u32(0), 0u);
	EXPECT_EQ(state.r[5].u32(0), 0u);
	EXPECT_EQ(state.r[6].u32(0), 1u);

	const SpuLoopBenchmarkPair pair = run_spu_loop_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kSpuLoopWorkloadLabel);
	ASSERT_TRUE(pair.interpreter.baseline.valid);
	ASSERT_TRUE(pair.jit.baseline.valid);
	EXPECT_TRUE(pair.interpreter.baseline.halted);
	EXPECT_TRUE(pair.jit.baseline.halted);
	EXPECT_FALSE(pair.interpreter.baseline.illegal);
	EXPECT_FALSE(pair.jit.baseline.illegal);
	EXPECT_FALSE(pair.interpreter.baseline.memory_fault);
	EXPECT_FALSE(pair.jit.baseline.memory_fault);
	EXPECT_FALSE(pair.interpreter.baseline.step_limit);
	EXPECT_FALSE(pair.jit.baseline.step_limit);
	EXPECT_EQ(pair.interpreter.baseline.steps, kSpuLoopExpectedSteps);
	EXPECT_EQ(pair.jit.baseline.steps, kSpuLoopExpectedSteps);
	EXPECT_EQ(pair.interpreter.baseline.signal, kSpuLoopStopSignal);
	EXPECT_EQ(pair.jit.baseline.signal, kSpuLoopStopSignal);
	EXPECT_NE(pair.interpreter.baseline.program_digest, 0u);
	EXPECT_NE(pair.jit.baseline.register_digest, 0u);
	EXPECT_NE(pair.jit.baseline.local_store_digest, 0u);
}

TEST(SpuLoopBenchmark, IncludesBoundedLaunchAndTransferWorkUnits)
{
	const SpuLoopBenchmark benchmark = run_spu_loop_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.iteration_count, 4u);
	EXPECT_EQ(benchmark.setup_instruction_count, 3u);
	EXPECT_EQ(benchmark.body_instruction_count, 4u);
	EXPECT_EQ(benchmark.program_bytes, 32u);
	EXPECT_EQ(benchmark.input_bytes, 0u);
	EXPECT_EQ(benchmark.output_bytes, 0u);
	EXPECT_EQ(benchmark.launch_units, 1u);
	EXPECT_EQ(benchmark.iteration_units, 16u);
	EXPECT_EQ(benchmark.input_transfer_units, 0u);
	EXPECT_EQ(benchmark.output_transfer_units, 0u);
	EXPECT_EQ(benchmark.execution_units, 20u);
	EXPECT_EQ(benchmark.total_units, 37u);
	EXPECT_LE(benchmark.total_units, kSpuLoopMaxWorkUnits);
	EXPECT_EQ(spu_loop_transfer_units(0), 0u);
	EXPECT_EQ(spu_loop_transfer_units(17), 3u);
}

TEST(SpuLoopBenchmark, JsonIsStableAndTimingFree)
{
	const SpuLoopBenchmarkPair pair = run_spu_loop_benchmark_pair();
	const std::string json = to_spu_loop_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_spu_loop_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"shape\"",             "\"iterations\"",        "\"setup_instructions\"",
	    "\"body_instructions\"", "\"program_bytes\"",     "\"work_units\"",
	    "\"iteration\"",         "\"input_transfer\"",    "\"output_transfer\"",
	    "\"execution\"",         "\"total\"",             "\"baseline\"",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"",        "\"ns\"",         "\"us\"",         "\"ms\"",
	    "\"hz\"",          "\"fps\"",        "\"latency\"",    "\"speedup\"",
	    "\"utilization\"", "\"wall\"",       "\"gpu\"",        "\"vulkan\"",
	    "\"cuda\"",        "\"host\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}

TEST(SpuLoopBenchmark, RejectsInvalidBaseline)
{
	const SpuLoopBenchmark invalid = make_spu_loop_benchmark(CpuBaselineSample{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.total_units, 0u);
	EXPECT_NE(to_spu_loop_benchmark_json(invalid).find("\"valid\":false"), std::string::npos);

	const CpuBaselineWorkload workload = make_spu_loop_cpu_workload();
	CpuBaselineSample wrong_label = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_label.workload = "other";
	EXPECT_FALSE(make_spu_loop_benchmark(wrong_label).valid);

	CpuBaselineSample wrong_count = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_count.program_word_count = kSpuLoopProgramWordCount + 1;
	EXPECT_FALSE(make_spu_loop_benchmark(wrong_count).valid);

	CpuBaselineSample oversized = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	oversized.steps = kSpuLoopMaxSteps + 1;
	EXPECT_FALSE(make_spu_loop_benchmark(oversized).valid);
}

TEST(SpuLoopBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const SpuLoopBenchmarkPair pair = run_spu_loop_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	SpuLoopBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(spu_loop_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_spu_loop_benchmark_pair_json(pair);
	EXPECT_NE(json.find("\"cpu_interpreter\""), std::string::npos);
	EXPECT_NE(json.find("\"cpu_jit\""), std::string::npos);

	const char* forbidden_backends[] = {
	    "\"cuda\"",
	    "\"gpu\"",
	    "\"cpu_adaptive\"",
	};
	for (const char* token : forbidden_backends)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
