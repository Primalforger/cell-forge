#include "../../src/accelerator/benchmark/multi_program_benchmark.h"

#include <gtest/gtest.h>

#include <array>
#include <string>

using namespace cellforge;

TEST(MultiProgramBenchmark, CanonicalProgramsMatchAcrossCpuBaselines)
{
	const std::array<CpuBaselineWorkload, kMultiProgramCount> workloads =
	    make_multi_program_cpu_workloads();
	ASSERT_EQ(workloads.size(), kMultiProgramCount);
	ASSERT_EQ(kMultiProgramSubworkloads.size(), kMultiProgramCount);
	ASSERT_EQ(kMultiProgramProgramWordCounts.size(), kMultiProgramCount);
	ASSERT_EQ(kMultiProgramExpectedSteps.size(), kMultiProgramCount);

	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		EXPECT_EQ(workloads[i].label, kMultiProgramSubworkloads[i]) << i;
		EXPECT_EQ(workloads[i].words.size(), kMultiProgramProgramWordCounts[i]) << i;
	}
	EXPECT_EQ(workloads[0].label, kVectorAddWorkloadLabel);
	EXPECT_EQ(workloads[1].label, kSpuLoopWorkloadLabel);
	EXPECT_EQ(workloads[2].label, kMatrixVectorWorkloadLabel);
	EXPECT_NE(workloads[0].label, workloads[1].label);
	EXPECT_NE(workloads[1].label, workloads[2].label);
	EXPECT_NE(workloads[0].label, workloads[2].label);

	const MultiProgramBenchmarkPair pair = run_multi_program_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kMultiProgramWorkloadLabel);
	ASSERT_EQ(pair.interpreter.baselines.size(), kMultiProgramCount);
	ASSERT_EQ(pair.jit.baselines.size(), kMultiProgramCount);

	const spu::u32 expected_signals[] = {
	    kVectorAddStopSignal,
	    kSpuLoopStopSignal,
	    kMatrixVectorStopSignal,
	};
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		EXPECT_TRUE(pair.interpreter.baselines[i].valid) << i;
		EXPECT_TRUE(pair.jit.baselines[i].valid) << i;
		EXPECT_TRUE(cpu_baseline_samples_equal(pair.interpreter.baselines[i],
		                                       pair.jit.baselines[i]))
		    << i;
		EXPECT_TRUE(pair.interpreter.baselines[i].halted) << i;
		EXPECT_TRUE(pair.jit.baselines[i].halted) << i;
		EXPECT_FALSE(pair.interpreter.baselines[i].illegal) << i;
		EXPECT_FALSE(pair.jit.baselines[i].illegal) << i;
		EXPECT_FALSE(pair.interpreter.baselines[i].memory_fault) << i;
		EXPECT_FALSE(pair.jit.baselines[i].memory_fault) << i;
		EXPECT_FALSE(pair.interpreter.baselines[i].step_limit) << i;
		EXPECT_FALSE(pair.jit.baselines[i].step_limit) << i;
		EXPECT_EQ(pair.interpreter.baselines[i].steps, kMultiProgramExpectedSteps[i]) << i;
		EXPECT_EQ(pair.jit.baselines[i].steps, kMultiProgramExpectedSteps[i]) << i;
		EXPECT_EQ(pair.interpreter.baselines[i].signal, expected_signals[i]) << i;
		EXPECT_EQ(pair.jit.baselines[i].signal, expected_signals[i]) << i;
		EXPECT_NE(pair.interpreter.baselines[i].program_digest, 0u) << i;
		EXPECT_NE(pair.interpreter.baselines[i].register_digest, 0u) << i;
		EXPECT_NE(pair.interpreter.baselines[i].local_store_digest, 0u) << i;
	}
}

TEST(MultiProgramBenchmark, IncludesBoundedLaunchAndAggregateWorkUnits)
{
	const MultiProgramBenchmark benchmark =
	    run_multi_program_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.program_count, 3u);
	EXPECT_EQ(benchmark.launch_units, 3u);
	EXPECT_EQ(benchmark.transfer_units, 16u);
	EXPECT_EQ(benchmark.iteration_units, 16u);
	EXPECT_EQ(benchmark.execution_units, 39u);
	EXPECT_EQ(benchmark.total_units, 74u);
	EXPECT_LE(benchmark.total_units, kMultiProgramMaxWorkUnits);
}

TEST(MultiProgramBenchmark, JsonIsStableAndTimingFree)
{
	const MultiProgramBenchmarkPair pair = run_multi_program_benchmark_pair();
	const std::string json = to_multi_program_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_multi_program_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"programs\"",
	    "\"label\"",
	    "\"baseline\"",
	    "\"work_units\"",
	    "\"launch\"",
	    "\"transfer\"",
	    "\"iteration\"",
	    "\"execution\"",
	    "\"total\"",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"",        "\"ns\"",         "\"us\"",         "\"ms\"",
	    "\"hz\"",          "\"fps\"",        "\"latency\"",    "\"speedup\"",
	    "\"utilization\"", "\"wall\"",       "\"gpu\"",        "\"vulkan\"",
	    "\"cuda\"",        "\"host\"",       "\"scheduler\"",  "\"thread\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}

TEST(MultiProgramBenchmark, RejectsInvalidBaseline)
{
	const std::array<CpuBaselineSample, kMultiProgramCount> invalid = {};
	EXPECT_FALSE(make_multi_program_benchmark(invalid).valid);

	std::array<CpuBaselineSample, kMultiProgramCount> samples = {};
	const std::array<CpuBaselineWorkload, kMultiProgramCount> workloads =
	    make_multi_program_cpu_workloads();
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		samples[i] = run_cpu_baseline(workloads[i], CpuBaselineBackend::interpreter);
	}
	ASSERT_TRUE(make_multi_program_benchmark(samples).valid);

	samples[1].workload = "other";
	EXPECT_FALSE(make_multi_program_benchmark(samples).valid);

	samples[1] = run_cpu_baseline(workloads[1], CpuBaselineBackend::interpreter);
	samples[2].program_word_count = kMultiProgramProgramWordCounts[2] + 1;
	EXPECT_FALSE(make_multi_program_benchmark(samples).valid);

	samples[2] = run_cpu_baseline(workloads[2], CpuBaselineBackend::interpreter);
	samples[0].steps = 0;
	EXPECT_FALSE(make_multi_program_benchmark(samples).valid);
}

TEST(MultiProgramBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const MultiProgramBenchmarkPair pair = run_multi_program_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		EXPECT_EQ(pair.interpreter.baselines[i].backend, "cpu_interpreter") << i;
		EXPECT_EQ(pair.jit.baselines[i].backend, "cpu_jit") << i;
	}

	MultiProgramBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(multi_program_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_multi_program_benchmark_pair_json(pair);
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
