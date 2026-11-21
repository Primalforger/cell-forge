#pragma once

#include "vector_add_benchmark.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kMatrixVectorWorkloadLabel = "benchmark_c.matrix_vector";
inline constexpr spu::u32 kMatrixVectorRowCount = 2;
inline constexpr spu::u32 kMatrixVectorColumnCount = 2;
inline constexpr spu::u32 kMatrixVectorLaneCount = 4;
inline constexpr spu::u32 kMatrixVectorElementBytes = 4;
inline constexpr spu::u32 kMatrixVectorStopSignal = 7;
inline constexpr spu::u64 kMatrixVectorMaxSteps = 16;
inline constexpr spu::u64 kMatrixVectorProgramWordCount = 13;
inline constexpr spu::u64 kMatrixVectorLaunchUnits = kVectorAddLaunchUnits;
inline constexpr spu::u64 kMatrixVectorMaxWorkUnits = 128;

inline CpuBaselineWorkload make_matrix_vector_cpu_workload()
{
	CpuBaselineWorkload workload;
	workload.label = kMatrixVectorWorkloadLabel;
	workload.load_address = 0x10000;
	workload.words = {
	    0x40800184u,
	    0x40800285u,
	    0x40800103u,
	    0x40800086u,
	    0xc0e10186u,
	    0x40800203u,
	    0xc0e14187u,
	    0x40800303u,
	    0x40800106u,
	    0xc1010186u,
	    0x40800403u,
	    0xc1014188u,
	    kMatrixVectorStopSignal,
	};
	workload.max_steps = kMatrixVectorMaxSteps;
	return workload;
}

struct MatrixVectorBenchmark
{
	bool valid = false;
	std::string workload = kMatrixVectorWorkloadLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 row_count = 0;
	spu::u32 column_count = 0;
	spu::u32 lane_count = 0;
	spu::u32 element_bytes = 0;
	spu::u64 matrix_bytes = 0;
	spu::u64 vector_bytes = 0;
	spu::u64 output_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 matrix_transfer_units = 0;
	spu::u64 vector_transfer_units = 0;
	spu::u64 output_transfer_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct MatrixVectorBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kMatrixVectorWorkloadLabel;
	MatrixVectorBenchmark interpreter;
	MatrixVectorBenchmark jit;
};

inline spu::u64 matrix_vector_transfer_units(spu::u64 bytes)
{
	return vector_add_transfer_units(bytes);
}

inline MatrixVectorBenchmark make_matrix_vector_benchmark(const CpuBaselineSample& baseline)
{
	MatrixVectorBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kMatrixVectorWorkloadLabel ||
	    baseline.program_word_count != kMatrixVectorProgramWordCount ||
	    baseline.steps > kMatrixVectorMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = baseline.workload;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.row_count = kMatrixVectorRowCount;
	benchmark.column_count = kMatrixVectorColumnCount;
	benchmark.lane_count = kMatrixVectorLaneCount;
	benchmark.element_bytes = kMatrixVectorElementBytes;
	benchmark.matrix_bytes = static_cast<spu::u64>(kMatrixVectorRowCount) *
	                         kMatrixVectorColumnCount * kMatrixVectorLaneCount *
	                         kMatrixVectorElementBytes;
	benchmark.vector_bytes = static_cast<spu::u64>(kMatrixVectorColumnCount) *
	                         kMatrixVectorLaneCount * kMatrixVectorElementBytes;
	benchmark.output_bytes = static_cast<spu::u64>(kMatrixVectorRowCount) *
	                         kMatrixVectorLaneCount * kMatrixVectorElementBytes;
	benchmark.launch_units = kMatrixVectorLaunchUnits;
	benchmark.matrix_transfer_units = matrix_vector_transfer_units(benchmark.matrix_bytes);
	benchmark.vector_transfer_units = matrix_vector_transfer_units(benchmark.vector_bytes);
	benchmark.output_transfer_units = matrix_vector_transfer_units(benchmark.output_bytes);
	benchmark.execution_units = baseline.steps;
	benchmark.total_units = benchmark.launch_units + benchmark.matrix_transfer_units +
	                        benchmark.vector_transfer_units + benchmark.output_transfer_units +
	                        benchmark.execution_units;
	if (benchmark.total_units > kMatrixVectorMaxWorkUnits)
	{
		return MatrixVectorBenchmark{};
	}
	return benchmark;
}

inline MatrixVectorBenchmark run_matrix_vector_benchmark(CpuBaselineBackend backend)
{
	return make_matrix_vector_benchmark(
	    run_cpu_baseline(make_matrix_vector_cpu_workload(), backend));
}

inline bool matrix_vector_benchmarks_equal(const MatrixVectorBenchmark& left,
                                           const MatrixVectorBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.row_count == right.row_count && left.column_count == right.column_count &&
	       left.lane_count == right.lane_count && left.element_bytes == right.element_bytes &&
	       left.matrix_bytes == right.matrix_bytes && left.vector_bytes == right.vector_bytes &&
	       left.output_bytes == right.output_bytes && left.launch_units == right.launch_units &&
	       left.matrix_transfer_units == right.matrix_transfer_units &&
	       left.vector_transfer_units == right.vector_transfer_units &&
	       left.output_transfer_units == right.output_transfer_units &&
	       left.execution_units == right.execution_units && left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline MatrixVectorBenchmarkPair run_matrix_vector_benchmark_pair()
{
	MatrixVectorBenchmarkPair pair;
	const CpuBaselineWorkload workload = make_matrix_vector_cpu_workload();
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(workload);
	pair.workload = workload.label;
	pair.interpreter = make_matrix_vector_benchmark(cpu_pair.interpreter);
	pair.jit = make_matrix_vector_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && matrix_vector_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_matrix_vector_benchmark_json(const MatrixVectorBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"rows\":" << benchmark.row_count
	    << ",\"columns\":" << benchmark.column_count << ",\"lanes\":" << benchmark.lane_count
	    << ",\"element_bytes\":" << benchmark.element_bytes
	    << ",\"matrix_bytes\":" << benchmark.matrix_bytes
	    << ",\"vector_bytes\":" << benchmark.vector_bytes
	    << ",\"output_bytes\":" << benchmark.output_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"matrix_transfer\":" << benchmark.matrix_transfer_units
	    << ",\"vector_transfer\":" << benchmark.vector_transfer_units
	    << ",\"output_transfer\":" << benchmark.output_transfer_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_matrix_vector_benchmark_pair_json(const MatrixVectorBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_matrix_vector_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_matrix_vector_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
