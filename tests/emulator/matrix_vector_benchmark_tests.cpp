#include "../../src/accelerator/benchmark/matrix_vector_benchmark.h"

#include "../spu/test_helpers.h"

#include <gtest/gtest.h>

#include <string>

using namespace cellforge;
using cellforge::spu::SpuOpcode;
using cellforge::spu::SpuState;
using cellforge::spu::spu_decode;
using cellforge::spu::testutil::enc4;
using cellforge::spu::testutil::enc_ri16;
using cellforge::spu::testutil::run_inst;

TEST(MatrixVectorBenchmark, CanonicalProgramMatchesAcrossCpuBaselines)
{
	const CpuBaselineWorkload workload = make_matrix_vector_cpu_workload();
	EXPECT_EQ(workload.label, kMatrixVectorWorkloadLabel);
	EXPECT_EQ(workload.words.size(), static_cast<std::size_t>(kMatrixVectorProgramWordCount));
	EXPECT_EQ(workload.max_steps, kMatrixVectorMaxSteps);

	const spu::u32 expected[] = {
	    0x40800184u, 0x40800285u, 0x40800103u, 0x40800086u, 0xc0e10186u, 0x40800203u,
	    0xc0e14187u, 0x40800303u, 0x40800106u, 0xc1010186u, 0x40800403u, 0xc1014188u,
	    kMatrixVectorStopSignal,
	};
	ASSERT_EQ(workload.words.size(), sizeof(expected) / sizeof(expected[0]));
	for (std::size_t i = 0; i < workload.words.size(); ++i)
	{
		EXPECT_EQ(workload.words[i], expected[i]) << i;
	}

	EXPECT_EQ(workload.words[0], enc_ri16(SpuOpcode::IL, 4, 0x0003));
	EXPECT_EQ(workload.words[1], enc_ri16(SpuOpcode::IL, 5, 0x0005));
	EXPECT_EQ(workload.words[2], enc_ri16(SpuOpcode::IL, 3, 0x0002));
	EXPECT_EQ(workload.words[3], enc_ri16(SpuOpcode::IL, 6, 0x0001));
	EXPECT_EQ(workload.words[4], enc4(SpuOpcode::MPYA, 7, 3, 4, 6));
	EXPECT_EQ(workload.words[5], enc_ri16(SpuOpcode::IL, 3, 0x0004));
	EXPECT_EQ(workload.words[6], enc4(SpuOpcode::MPYA, 7, 3, 5, 7));
	EXPECT_EQ(workload.words[7], enc_ri16(SpuOpcode::IL, 3, 0x0006));
	EXPECT_EQ(workload.words[8], enc_ri16(SpuOpcode::IL, 6, 0x0002));
	EXPECT_EQ(workload.words[9], enc4(SpuOpcode::MPYA, 8, 3, 4, 6));
	EXPECT_EQ(workload.words[10], enc_ri16(SpuOpcode::IL, 3, 0x0008));
	EXPECT_EQ(workload.words[11], enc4(SpuOpcode::MPYA, 8, 3, 5, 8));

	EXPECT_EQ(spu_decode(workload.words[4]).op, SpuOpcode::MPYA);
	EXPECT_EQ(spu_decode(workload.words[4]).rt4, 7u);
	EXPECT_EQ(spu_decode(workload.words[4]).ra, 3u);
	EXPECT_EQ(spu_decode(workload.words[4]).rb, 4u);
	EXPECT_EQ(spu_decode(workload.words[4]).rt, 6u);
	EXPECT_EQ(spu_decode(workload.words[6]).op, SpuOpcode::MPYA);
	EXPECT_EQ(spu_decode(workload.words[6]).rt4, 7u);
	EXPECT_EQ(spu_decode(workload.words[6]).rb, 5u);
	EXPECT_EQ(spu_decode(workload.words[6]).rt, 7u);
	EXPECT_EQ(spu_decode(workload.words[9]).op, SpuOpcode::MPYA);
	EXPECT_EQ(spu_decode(workload.words[9]).rt4, 8u);
	EXPECT_EQ(spu_decode(workload.words[9]).rb, 4u);
	EXPECT_EQ(spu_decode(workload.words[9]).rt, 6u);
	EXPECT_EQ(spu_decode(workload.words[11]).op, SpuOpcode::MPYA);
	EXPECT_EQ(spu_decode(workload.words[11]).rt4, 8u);
	EXPECT_EQ(spu_decode(workload.words[11]).rb, 5u);
	EXPECT_EQ(spu_decode(workload.words[11]).rt, 8u);
	EXPECT_EQ(spu_decode(workload.words[12]).op, SpuOpcode::STOP);

	SpuState state;
	state.clear();
	for (const spu::u32 word : workload.words)
	{
		run_inst(state, word);
	}
	EXPECT_EQ(state.r[7].u32(0), 27u);
	EXPECT_EQ(state.r[8].u32(0), 60u);
	EXPECT_TRUE(state.halted);
	EXPECT_EQ(state.signal_code, kMatrixVectorStopSignal);

	const MatrixVectorBenchmarkPair pair = run_matrix_vector_benchmark_pair();
	EXPECT_TRUE(pair.valid);
	EXPECT_TRUE(pair.match);
	EXPECT_EQ(pair.workload, kMatrixVectorWorkloadLabel);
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
	EXPECT_EQ(pair.interpreter.baseline.steps, kMatrixVectorProgramWordCount);
	EXPECT_EQ(pair.jit.baseline.steps, kMatrixVectorProgramWordCount);
	EXPECT_EQ(pair.interpreter.baseline.signal, kMatrixVectorStopSignal);
	EXPECT_EQ(pair.jit.baseline.signal, kMatrixVectorStopSignal);
	EXPECT_NE(pair.interpreter.baseline.program_digest, 0u);
	EXPECT_NE(pair.jit.baseline.register_digest, 0u);
	EXPECT_NE(pair.jit.baseline.local_store_digest, 0u);
}

TEST(MatrixVectorBenchmark, IncludesBoundedLaunchAndTransferWorkUnits)
{
	const MatrixVectorBenchmark benchmark =
	    run_matrix_vector_benchmark(CpuBaselineBackend::interpreter);
	EXPECT_TRUE(benchmark.valid);
	EXPECT_EQ(benchmark.row_count, 2u);
	EXPECT_EQ(benchmark.column_count, 2u);
	EXPECT_EQ(benchmark.lane_count, 4u);
	EXPECT_EQ(benchmark.element_bytes, 4u);
	EXPECT_EQ(benchmark.matrix_bytes, 64u);
	EXPECT_EQ(benchmark.vector_bytes, 32u);
	EXPECT_EQ(benchmark.output_bytes, 32u);
	EXPECT_EQ(benchmark.launch_units, 1u);
	EXPECT_EQ(benchmark.matrix_transfer_units, 5u);
	EXPECT_EQ(benchmark.vector_transfer_units, 3u);
	EXPECT_EQ(benchmark.output_transfer_units, 3u);
	EXPECT_EQ(benchmark.execution_units, 13u);
	EXPECT_EQ(benchmark.total_units, 25u);
	EXPECT_LE(benchmark.total_units, kMatrixVectorMaxWorkUnits);
	EXPECT_EQ(matrix_vector_transfer_units(0), 0u);
	EXPECT_EQ(matrix_vector_transfer_units(17), 3u);
	EXPECT_EQ(matrix_vector_transfer_units(64), 5u);
}

TEST(MatrixVectorBenchmark, JsonIsStableAndTimingFree)
{
	const MatrixVectorBenchmarkPair pair = run_matrix_vector_benchmark_pair();
	const std::string json = to_matrix_vector_benchmark_pair_json(pair);
	EXPECT_EQ(json, to_matrix_vector_benchmark_pair_json(pair));

	const char* expected[] = {
	    "\"shape\"",         "\"rows\"",         "\"columns\"",   "\"matrix_bytes\"",
	    "\"vector_bytes\"",  "\"output_bytes\"", "\"work_units\"", "\"launch\"",
	    "\"matrix_transfer\"", "\"vector_transfer\"", "\"output_transfer\"", "\"execution\"",
	    "\"total\"",         "\"baseline\"",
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

TEST(MatrixVectorBenchmark, RejectsInvalidBaseline)
{
	const MatrixVectorBenchmark invalid = make_matrix_vector_benchmark(CpuBaselineSample{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.total_units, 0u);
	EXPECT_NE(to_matrix_vector_benchmark_json(invalid).find("\"valid\":false"), std::string::npos);

	const CpuBaselineWorkload workload = make_matrix_vector_cpu_workload();
	CpuBaselineSample wrong_label =
	    run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_label.workload = "other";
	EXPECT_FALSE(make_matrix_vector_benchmark(wrong_label).valid);

	CpuBaselineSample wrong_count =
	    run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	wrong_count.program_word_count = kMatrixVectorProgramWordCount + 1;
	EXPECT_FALSE(make_matrix_vector_benchmark(wrong_count).valid);

	CpuBaselineSample oversized =
	    run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	oversized.steps = kMatrixVectorMaxSteps + 1;
	EXPECT_FALSE(make_matrix_vector_benchmark(oversized).valid);
}

TEST(MatrixVectorBenchmark, PreservesBackendIdentityWithoutAdapterRegistration)
{
	const MatrixVectorBenchmarkPair pair = run_matrix_vector_benchmark_pair();
	ASSERT_TRUE(pair.valid);
	EXPECT_EQ(pair.interpreter.backend, "cpu_interpreter");
	EXPECT_EQ(pair.jit.backend, "cpu_jit");

	MatrixVectorBenchmark copied = pair.interpreter;
	copied.backend = pair.jit.backend;
	EXPECT_TRUE(matrix_vector_benchmarks_equal(pair.interpreter, copied));

	const std::string json = to_matrix_vector_benchmark_pair_json(pair);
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
