#include "../../src/accelerator/benchmark/dma_compute_benchmark.h"

#include <gtest/gtest.h>

#include <string>

using namespace cellforge;

TEST(DmaComputeBenchmark, CanonicalProgramMatchesAcrossCpuBaselines)
{
	const CpuBaselineWorkload workload = make_dma_compute_cpu_workload();
	EXPECT_EQ(workload.label, kDmaComputeWorkloadLabel);
	EXPECT_EQ(workload.words.size(), static_cast<std::size_t>(kDmaComputeProgramWordCount));
	EXPECT_EQ(workload.max_steps, kDmaComputeMaxSteps);
	EXPECT_EQ(workload.words, make_vector_add_cpu_workload().words);

	const DmaComputeBenchmarkPair pair = run_dma_compute_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kDmaComputeWorkloadLabel);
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
	EXPECT_EQ(pair.interpreter.baseline.steps, 6u);
	EXPECT_EQ(pair.jit.baseline.steps, 6u);
	EXPECT_EQ(pair.interpreter.baseline.signal, kVectorAddStopSignal);
	EXPECT_EQ(pair.jit.baseline.signal, kVectorAddStopSignal);
	EXPECT_NE(pair.interpreter.baseline.program_digest, 0u);
	EXPECT_NE(pair.jit.baseline.register_digest, 0u);
	EXPECT_NE(pair.jit.baseline.local_store_digest, 0u);
}

TEST(DmaComputeBenchmark, IncludesBoundedLaunchTransferAndDmaCommandWorkUnits)
{
	const DmaComputeBenchmark benchmark =
	    run_dma_compute_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.lane_count, 4u);
	EXPECT_EQ(benchmark.element_bytes, 4u);
	EXPECT_EQ(benchmark.vector_count, 2u);
	EXPECT_EQ(benchmark.get_commands, 2u);
	EXPECT_EQ(benchmark.put_commands, 1u);
	EXPECT_EQ(benchmark.input_bytes, 32u);
	EXPECT_EQ(benchmark.output_bytes, 16u);
	EXPECT_EQ(benchmark.launch_units, 1u);
	EXPECT_EQ(benchmark.input_transfer_units, 3u);
	EXPECT_EQ(benchmark.output_transfer_units, 2u);
	EXPECT_EQ(benchmark.dma_command_units, 3u);
	EXPECT_EQ(benchmark.execution_units, 6u);
	EXPECT_EQ(benchmark.total_units, 15u);
	EXPECT_LE(benchmark.total_units, kDmaComputeMaxWorkUnits);
	EXPECT_EQ(dma_compute_transfer_units(0), 0u);
	EXPECT_EQ(dma_compute_transfer_units(17), 3u);
}

TEST(DmaComputeBenchmark, JsonIsStableAndTimingFree)
{
	const DmaComputeBenchmarkPair pair = run_dma_compute_benchmark_pair();
	const std::string json = to_dma_compute_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_dma_compute_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"shape\"",          "\"get_commands\"", "\"put_commands\"", "\"input_bytes\"",
	    "\"output_bytes\"",   "\"work_units\"",   "\"input_transfer\"",
	    "\"output_transfer\"", "\"dma_commands\"", "\"execution\"",   "\"total\"",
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

TEST(DmaComputeBenchmark, RejectsInvalidBaseline)
{
	const DmaComputeBenchmark invalid = make_dma_compute_benchmark(CpuBaselineSample{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.total_units, 0u);
	EXPECT_NE(to_dma_compute_benchmark_json(invalid).find("\"valid\":false"), std::string::npos);

	const CpuBaselineWorkload workload = make_dma_compute_cpu_workload();
	CpuBaselineSample wrong_label =
	    run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_label.workload = "other";
	EXPECT_FALSE(make_dma_compute_benchmark(wrong_label).valid);

	CpuBaselineSample wrong_count =
	    run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_count.program_word_count = kDmaComputeProgramWordCount + 1;
	EXPECT_FALSE(make_dma_compute_benchmark(wrong_count).valid);

	CpuBaselineSample oversized = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	oversized.steps = kDmaComputeMaxSteps + 1;
	EXPECT_FALSE(make_dma_compute_benchmark(oversized).valid);
}

TEST(DmaComputeBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const DmaComputeBenchmarkPair pair = run_dma_compute_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	DmaComputeBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(dma_compute_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_dma_compute_benchmark_pair_json(pair);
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
