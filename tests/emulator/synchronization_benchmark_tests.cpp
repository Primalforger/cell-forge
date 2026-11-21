#include "../../src/accelerator/benchmark/synchronization_benchmark.h"

#include "../spu/test_helpers.h"

#include <gtest/gtest.h>

#include <cstddef>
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

TEST(SynchronizationBenchmark, CanonicalProgramMatchesAcrossCpuBaselines)
{
	const CpuBaselineWorkload workload = make_synchronization_cpu_workload();
	EXPECT_EQ(workload.label, kSynchronizationWorkloadLabel);
	EXPECT_EQ(workload.words.size(), static_cast<std::size_t>(kSynchronizationProgramWordCount));
	EXPECT_EQ(workload.max_steps, kSynchronizationMaxSteps);

	const spu::u32 expected[] = {
	    0x40800183u, 0x40800004u, 0x40800085u, 0x1c008204u, 0x0800c283u, 0x00400000u,
	    0x00600000u, 0x4c000187u, 0x217ffd87u, 0x20000107u, 0x1c004204u,
	    kSynchronizationStopSignal,
	};
	ASSERT_EQ(workload.words.size(), sizeof(expected) / sizeof(expected[0]));
	for (std::size_t i = 0; i < workload.words.size(); ++i)
	{
		EXPECT_EQ(workload.words[i], expected[i]) << i;
	}

	EXPECT_EQ(workload.words[0], enc_ri16(SpuOpcode::IL, 3, 0x0003));
	EXPECT_EQ(workload.words[1], enc_ri16(SpuOpcode::IL, 4, 0x0000));
	EXPECT_EQ(workload.words[2], enc_ri16(SpuOpcode::IL, 5, 0x0001));
	EXPECT_EQ(workload.words[3], enc_rri(SpuOpcode::AI, 4, 4, 2, 10));
	EXPECT_EQ(workload.words[4], enc3(SpuOpcode::SF, 3, 5, 3));
	EXPECT_EQ(workload.words[5], 0x002u << 21);
	EXPECT_EQ(workload.words[6], 0x003u << 21);
	EXPECT_EQ(workload.words[7], enc_rri(SpuOpcode::CGTI, 7, 3, 0, 10));
	EXPECT_EQ(workload.words[8], enc_ri16(SpuOpcode::BRNZ, 7, 0xfffb));
	EXPECT_EQ(workload.words[9], enc_ri16(SpuOpcode::BRZ, 7, 0x0002));
	EXPECT_EQ(workload.words[10], enc_rri(SpuOpcode::AI, 4, 4, 1, 10));

	EXPECT_EQ(spu_decode(workload.words[5]).op, SpuOpcode::SYNC);
	EXPECT_EQ(spu_decode(workload.words[6]).op, SpuOpcode::DSYNC);
	EXPECT_EQ(spu_decode(workload.words[8]).op, SpuOpcode::BRNZ);
	EXPECT_EQ(spu_decode(workload.words[8]).rt, 7u);
	EXPECT_EQ(spu_decode(workload.words[9]).op, SpuOpcode::BRZ);
	EXPECT_EQ(spu_decode(workload.words[9]).rt, 7u);
	EXPECT_EQ(spu_decode(workload.words[11]).op, SpuOpcode::STOP);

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
	EXPECT_EQ(result.steps, kSynchronizationExpectedSteps);
	EXPECT_EQ(result.signal, kSynchronizationStopSignal);
	EXPECT_EQ(state.r[3].u32(0), 0u);
	EXPECT_EQ(state.r[4].u32(0), 6u);
	EXPECT_EQ(state.r[7].u32(0), 0u);

	const SynchronizationBenchmarkPair pair = run_synchronization_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kSynchronizationWorkloadLabel);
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
	EXPECT_EQ(pair.interpreter.baseline.steps, kSynchronizationExpectedSteps);
	EXPECT_EQ(pair.jit.baseline.steps, kSynchronizationExpectedSteps);
	EXPECT_EQ(pair.interpreter.baseline.signal, kSynchronizationStopSignal);
	EXPECT_EQ(pair.jit.baseline.signal, kSynchronizationStopSignal);
	EXPECT_NE(pair.interpreter.baseline.program_digest, 0u);
	EXPECT_NE(pair.jit.baseline.register_digest, 0u);
	EXPECT_NE(pair.jit.baseline.local_store_digest, 0u);
}

TEST(SynchronizationBenchmark, IncludesBoundedLaunchSyncAndBranchWorkUnits)
{
	const SynchronizationBenchmark benchmark =
	    run_synchronization_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.counter_initial, 3u);
	EXPECT_EQ(benchmark.accumulator_step, 2u);
	EXPECT_EQ(benchmark.iteration_count, 3u);
	EXPECT_EQ(benchmark.sync_instruction_count, 6u);
	EXPECT_EQ(benchmark.branch_instruction_count, 4u);
	EXPECT_EQ(benchmark.program_bytes, 48u);
	EXPECT_EQ(benchmark.launch_units, 1u);
	EXPECT_EQ(benchmark.sync_units, 6u);
	EXPECT_EQ(benchmark.branch_units, 4u);
	EXPECT_EQ(benchmark.execution_units, 23u);
	EXPECT_EQ(benchmark.total_units, 34u);
	EXPECT_LE(benchmark.total_units, kSynchronizationMaxWorkUnits);
}

TEST(SynchronizationBenchmark, JsonIsStableAndTimingFree)
{
	const SynchronizationBenchmarkPair pair = run_synchronization_benchmark_pair();
	const std::string json = to_synchronization_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_synchronization_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"counter\"",       "\"accumulator_step\"", "\"iterations\"",
	    "\"sync_instructions\"", "\"branch_instructions\"", "\"program_bytes\"",
	    "\"work_units\"",    "\"sync\"",             "\"branch\"",
	    "\"execution\"",     "\"total\"",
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

TEST(SynchronizationBenchmark, RejectsInvalidBaseline)
{
	const SynchronizationBenchmark invalid = make_synchronization_benchmark(CpuBaselineSample{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.total_units, 0u);
	EXPECT_NE(to_synchronization_benchmark_json(invalid).find("\"valid\":false"),
	          std::string::npos);

	const CpuBaselineWorkload workload = make_synchronization_cpu_workload();
	CpuBaselineSample wrong_label = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_label.workload = "other";
	EXPECT_FALSE(make_synchronization_benchmark(wrong_label).valid);

	CpuBaselineSample wrong_count = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_count.program_word_count = kSynchronizationProgramWordCount + 1;
	EXPECT_FALSE(make_synchronization_benchmark(wrong_count).valid);

	CpuBaselineSample oversized = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	oversized.steps = kSynchronizationMaxSteps + 1;
	EXPECT_FALSE(make_synchronization_benchmark(oversized).valid);
}

TEST(SynchronizationBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const SynchronizationBenchmarkPair pair = run_synchronization_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	SynchronizationBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(synchronization_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_synchronization_benchmark_pair_json(pair);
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
