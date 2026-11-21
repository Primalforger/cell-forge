#include "../../src/accelerator/benchmark/vector_add_benchmark.h"

#include <gtest/gtest.h>

#include <string>

using namespace cellforge;

TEST(VectorAddBenchmark, CanonicalProgramMatchesAcrossCpuBaselines)
{
	const CpuBaselineWorkload workload = make_vector_add_cpu_workload();
	EXPECT_EQ(workload.label, kVectorAddWorkloadLabel);
	EXPECT_EQ(workload.words.size(), static_cast<std::size_t>(kVectorAddProgramWordCount));
	EXPECT_EQ(workload.max_steps, kVectorAddMaxSteps);

	const VectorAddBenchmarkPair pair = run_vector_add_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kVectorAddWorkloadLabel);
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
	EXPECT_EQ(pair.interpreter.baseline.steps, kVectorAddProgramWordCount);
	EXPECT_EQ(pair.jit.baseline.steps, kVectorAddProgramWordCount);
	EXPECT_EQ(pair.interpreter.baseline.signal, kVectorAddStopSignal);
	EXPECT_EQ(pair.jit.baseline.signal, kVectorAddStopSignal);
	EXPECT_NE(pair.interpreter.baseline.program_digest, 0u);
	EXPECT_NE(pair.jit.baseline.register_digest, 0u);
	EXPECT_NE(pair.jit.baseline.local_store_digest, 0u);
}

TEST(VectorAddBenchmark, IncludesBoundedLaunchAndTransferWorkUnits)
{
	const VectorAddBenchmark benchmark =
	    run_vector_add_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.lane_count, 4u);
	EXPECT_EQ(benchmark.element_bytes, 4u);
	EXPECT_EQ(benchmark.input_bytes, 32u);
	EXPECT_EQ(benchmark.output_bytes, 16u);
	EXPECT_EQ(benchmark.launch_units, 1u);
	EXPECT_EQ(benchmark.input_transfer_units, 3u);
	EXPECT_EQ(benchmark.output_transfer_units, 2u);
	EXPECT_EQ(benchmark.execution_units, 6u);
	EXPECT_EQ(benchmark.total_units, 12u);
	EXPECT_LE(benchmark.total_units, kVectorAddMaxWorkUnits);
	EXPECT_EQ(vector_add_transfer_units(0), 0u);
	EXPECT_EQ(vector_add_transfer_units(17), 3u);
}

TEST(VectorAddBenchmark, JsonIsStableAndTimingFree)
{
	const VectorAddBenchmarkPair pair = run_vector_add_benchmark_pair();
	const std::string json = to_vector_add_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_vector_add_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"work_units\"", "\"launch\"",   "\"input_transfer\"", "\"output_transfer\"",
	    "\"execution\"",  "\"total\"",    "\"baseline\"",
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

TEST(VectorAddBenchmark, RejectsInvalidBaseline)
{
	const VectorAddBenchmark invalid = make_vector_add_benchmark(CpuBaselineSample{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.total_units, 0u);
	EXPECT_NE(to_vector_add_benchmark_json(invalid).find("\"valid\":false"),
	          std::string::npos);

	const CpuBaselineWorkload workload = make_vector_add_cpu_workload();
	CpuBaselineSample wrong_label = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_label.workload = "other";
	EXPECT_FALSE(make_vector_add_benchmark(wrong_label).valid);

	CpuBaselineSample oversized = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	oversized.steps = kVectorAddMaxSteps + 1;
	EXPECT_FALSE(make_vector_add_benchmark(oversized).valid);
}

TEST(VectorAddBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const VectorAddBenchmarkPair pair = run_vector_add_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	VectorAddBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(vector_add_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_vector_add_benchmark_pair_json(pair);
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
