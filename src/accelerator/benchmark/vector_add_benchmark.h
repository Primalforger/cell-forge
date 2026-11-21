#pragma once

#include "../baseline/cpu_execution_baseline.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kVectorAddWorkloadLabel = "benchmark_a.vector_add";
inline constexpr spu::u32 kVectorAddLaneCount = 4;
inline constexpr spu::u32 kVectorAddElementBytes = 4;
inline constexpr spu::u32 kVectorAddVectorCount = 2;
inline constexpr spu::u32 kVectorAddStopSignal = 7;
inline constexpr spu::u64 kVectorAddMaxSteps = 16;
inline constexpr spu::u64 kVectorAddProgramWordCount = 6;
inline constexpr spu::u64 kVectorAddLaunchUnits = 1;
inline constexpr spu::u64 kVectorAddTransferBlockBytes = 16;
inline constexpr spu::u64 kVectorAddTransferSetupUnits = 1;
inline constexpr spu::u64 kVectorAddMaxWorkUnits = 64;

inline CpuBaselineWorkload make_vector_add_cpu_workload()
{
	CpuBaselineWorkload workload;
	workload.label = kVectorAddWorkloadLabel;
	workload.load_address = 0x10000;
	workload.words = {
	    0x41000083u,
	    0x41800103u,
	    0x41000804u,
	    0x41801004u,
	    0x18010185u,
	    kVectorAddStopSignal,
	};
	workload.max_steps = kVectorAddMaxSteps;
	return workload;
}

struct VectorAddBenchmark
{
	bool valid = false;
	std::string workload = kVectorAddWorkloadLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 lane_count = 0;
	spu::u32 element_bytes = 0;
	spu::u64 input_bytes = 0;
	spu::u64 output_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 input_transfer_units = 0;
	spu::u64 output_transfer_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct VectorAddBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kVectorAddWorkloadLabel;
	VectorAddBenchmark interpreter;
	VectorAddBenchmark jit;
};

inline spu::u64 vector_add_transfer_units(spu::u64 bytes)
{
	if (bytes == 0)
	{
		return 0;
	}
	return kVectorAddTransferSetupUnits +
	       (bytes + kVectorAddTransferBlockBytes - 1) / kVectorAddTransferBlockBytes;
}

inline VectorAddBenchmark make_vector_add_benchmark(const CpuBaselineSample& baseline)
{
	VectorAddBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kVectorAddWorkloadLabel ||
	    baseline.program_word_count != kVectorAddProgramWordCount ||
	    baseline.steps > kVectorAddMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = baseline.workload;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.lane_count = kVectorAddLaneCount;
	benchmark.element_bytes = kVectorAddElementBytes;
	benchmark.input_bytes = static_cast<spu::u64>(kVectorAddVectorCount) *
	                        kVectorAddLaneCount * kVectorAddElementBytes;
	benchmark.output_bytes = static_cast<spu::u64>(kVectorAddLaneCount) *
	                         kVectorAddElementBytes;
	benchmark.launch_units = kVectorAddLaunchUnits;
	benchmark.input_transfer_units = vector_add_transfer_units(benchmark.input_bytes);
	benchmark.output_transfer_units = vector_add_transfer_units(benchmark.output_bytes);
	benchmark.execution_units = baseline.steps;
	benchmark.total_units = benchmark.launch_units + benchmark.input_transfer_units +
	                        benchmark.output_transfer_units + benchmark.execution_units;
	if (benchmark.total_units > kVectorAddMaxWorkUnits)
	{
		return VectorAddBenchmark{};
	}
	return benchmark;
}

inline VectorAddBenchmark run_vector_add_benchmark(CpuBaselineBackend backend)
{
	return make_vector_add_benchmark(run_cpu_baseline(make_vector_add_cpu_workload(), backend));
}

inline bool vector_add_benchmarks_equal(const VectorAddBenchmark& left,
                                        const VectorAddBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.lane_count == right.lane_count && left.element_bytes == right.element_bytes &&
	       left.input_bytes == right.input_bytes && left.output_bytes == right.output_bytes &&
	       left.launch_units == right.launch_units &&
	       left.input_transfer_units == right.input_transfer_units &&
	       left.output_transfer_units == right.output_transfer_units &&
	       left.execution_units == right.execution_units &&
	       left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline VectorAddBenchmarkPair run_vector_add_benchmark_pair()
{
	VectorAddBenchmarkPair pair;
	const CpuBaselineWorkload workload = make_vector_add_cpu_workload();
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(workload);
	pair.workload = workload.label;
	pair.interpreter = make_vector_add_benchmark(cpu_pair.interpreter);
	pair.jit = make_vector_add_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && vector_add_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_vector_add_benchmark_json(const VectorAddBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"lanes\":" << benchmark.lane_count
	    << ",\"element_bytes\":" << benchmark.element_bytes
	    << ",\"input_bytes\":" << benchmark.input_bytes
	    << ",\"output_bytes\":" << benchmark.output_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"input_transfer\":" << benchmark.input_transfer_units
	    << ",\"output_transfer\":" << benchmark.output_transfer_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_vector_add_benchmark_pair_json(const VectorAddBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_vector_add_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_vector_add_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
