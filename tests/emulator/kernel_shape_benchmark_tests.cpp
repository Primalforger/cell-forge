#include "../../src/accelerator/benchmark/kernel_shape_benchmark.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

using namespace cellforge;

TEST(KernelShapeBenchmark, CanonicalProgramMatchesAcrossCpuBaselines)
{
	const CpuBaselineWorkload workload = make_kernel_shape_cpu_workload();
	const CpuBaselineWorkload vector_add = make_vector_add_cpu_workload();
	EXPECT_EQ(workload.label, vector_add.label);
	EXPECT_EQ(workload.load_address, vector_add.load_address);
	EXPECT_EQ(workload.words, vector_add.words);
	EXPECT_EQ(workload.max_steps, vector_add.max_steps);
	EXPECT_EQ(workload.words.size(), static_cast<std::size_t>(kVectorAddProgramWordCount));

	const KernelShapeBenchmarkPair pair = run_kernel_shape_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kKernelShapeWorkloadLabel);
	ASSERT_TRUE(pair.interpreter.baseline.valid);
	ASSERT_TRUE(pair.jit.baseline.valid);
	EXPECT_EQ(pair.interpreter.baseline.workload, kVectorAddWorkloadLabel);
	EXPECT_EQ(pair.jit.baseline.workload, kVectorAddWorkloadLabel);
	EXPECT_TRUE(pair.interpreter.baseline.halted);
	EXPECT_TRUE(pair.jit.baseline.halted);
	EXPECT_FALSE(pair.interpreter.baseline.illegal);
	EXPECT_FALSE(pair.jit.baseline.illegal);
	EXPECT_FALSE(pair.interpreter.baseline.memory_fault);
	EXPECT_FALSE(pair.jit.baseline.memory_fault);
	EXPECT_FALSE(pair.interpreter.baseline.step_limit);
	EXPECT_FALSE(pair.jit.baseline.step_limit);
	EXPECT_EQ(pair.interpreter.baseline.steps, pair.jit.baseline.steps);
	EXPECT_EQ(pair.interpreter.baseline.signal, kVectorAddStopSignal);
	EXPECT_EQ(pair.jit.baseline.signal, kVectorAddStopSignal);
	EXPECT_NE(pair.interpreter.baseline.program_digest, 0u);
	EXPECT_NE(pair.jit.baseline.register_digest, 0u);
	EXPECT_NE(pair.jit.baseline.local_store_digest, 0u);
}

TEST(KernelShapeBenchmark, IncludesBoundedGridThreadTransferAndExecutionWorkUnits)
{
	const KernelShapeBenchmark benchmark =
	    run_kernel_shape_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.source, kKernelShapeSourceLabel);
	EXPECT_EQ(benchmark.block_count, 2u);
	EXPECT_EQ(benchmark.threads_per_block, 4u);
	EXPECT_EQ(benchmark.total_threads, 8u);
	EXPECT_EQ(benchmark.elements_per_thread, 1u);
	EXPECT_EQ(benchmark.total_elements, 8u);
	EXPECT_EQ(benchmark.element_bytes, 4u);
	EXPECT_EQ(benchmark.input_bytes, 32u);
	EXPECT_EQ(benchmark.output_bytes, 16u);
	EXPECT_EQ(benchmark.launch_units, 1u);
	EXPECT_EQ(benchmark.input_transfer_units, 3u);
	EXPECT_EQ(benchmark.output_transfer_units, 2u);
	EXPECT_EQ(benchmark.block_units, 2u);
	EXPECT_EQ(benchmark.thread_units, 8u);
	EXPECT_EQ(benchmark.execution_units, benchmark.baseline.steps * benchmark.block_count);
	EXPECT_EQ(benchmark.total_units, 28u);
	EXPECT_LE(benchmark.total_units, kKernelShapeMaxWorkUnits);
}

TEST(KernelShapeBenchmark, JsonIsStableAndTimingFree)
{
	const KernelShapeBenchmarkPair pair = run_kernel_shape_benchmark_pair();
	const std::string json = to_kernel_shape_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_kernel_shape_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"source\"",        "\"blocks\"",     "\"threads_per_block\"", "\"threads\"",
	    "\"elements\"",      "\"input_bytes\"", "\"output_bytes\"",      "\"work_units\"",
	    "\"block\"",         "\"thread\"",     "\"execution\"",         "\"total\"",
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

TEST(KernelShapeBenchmark, RejectsInvalidBaseline)
{
	const KernelShapeBenchmark invalid = make_kernel_shape_benchmark(CpuBaselineSample{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.total_units, 0u);
	EXPECT_NE(to_kernel_shape_benchmark_json(invalid).find("\"valid\":false"), std::string::npos);

	const CpuBaselineWorkload workload = make_kernel_shape_cpu_workload();
	CpuBaselineSample wrong_label = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_label.workload = "other";
	EXPECT_FALSE(make_kernel_shape_benchmark(wrong_label).valid);

	CpuBaselineSample wrong_count = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_count.program_word_count = kVectorAddProgramWordCount + 1;
	EXPECT_FALSE(make_kernel_shape_benchmark(wrong_count).valid);

	CpuBaselineSample oversized = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	oversized.steps = kKernelShapeMaxSteps + 1;
	EXPECT_FALSE(make_kernel_shape_benchmark(oversized).valid);
}

TEST(KernelShapeBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const KernelShapeBenchmarkPair pair = run_kernel_shape_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	KernelShapeBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(kernel_shape_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_kernel_shape_benchmark_pair_json(pair);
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
