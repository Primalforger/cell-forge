#pragma once

#include "vector_add_benchmark.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kDmaComputeWorkloadLabel = "benchmark_f.dma_compute";
inline constexpr spu::u32 kDmaComputeLaneCount = kVectorAddLaneCount;
inline constexpr spu::u32 kDmaComputeElementBytes = kVectorAddElementBytes;
inline constexpr spu::u32 kDmaComputeVectorCount = kVectorAddVectorCount;
inline constexpr spu::u32 kDmaComputeGetCommands = 2;
inline constexpr spu::u32 kDmaComputePutCommands = 1;
inline constexpr spu::u64 kDmaComputeInputBytes = static_cast<spu::u64>(kDmaComputeVectorCount) *
                                                  kDmaComputeLaneCount *
                                                  kDmaComputeElementBytes;
inline constexpr spu::u64 kDmaComputeOutputBytes =
    static_cast<spu::u64>(kDmaComputeLaneCount) * kDmaComputeElementBytes;
inline constexpr spu::u64 kDmaComputeProgramWordCount = kVectorAddProgramWordCount;
inline constexpr spu::u64 kDmaComputeMaxSteps = kVectorAddMaxSteps;
inline constexpr spu::u64 kDmaComputeLaunchUnits = kVectorAddLaunchUnits;
inline constexpr spu::u64 kDmaComputeMaxWorkUnits = 32;

inline CpuBaselineWorkload make_dma_compute_cpu_workload()
{
	CpuBaselineWorkload workload = make_vector_add_cpu_workload();
	workload.label = kDmaComputeWorkloadLabel;
	return workload;
}

inline spu::u64 dma_compute_transfer_units(spu::u64 bytes)
{
	return vector_add_transfer_units(bytes);
}

struct DmaComputeBenchmark
{
	bool valid = false;
	std::string workload = kDmaComputeWorkloadLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 lane_count = 0;
	spu::u32 element_bytes = 0;
	spu::u32 vector_count = 0;
	spu::u32 get_commands = 0;
	spu::u32 put_commands = 0;
	spu::u64 input_bytes = 0;
	spu::u64 output_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 input_transfer_units = 0;
	spu::u64 output_transfer_units = 0;
	spu::u64 dma_command_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct DmaComputeBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kDmaComputeWorkloadLabel;
	DmaComputeBenchmark interpreter;
	DmaComputeBenchmark jit;
};

inline DmaComputeBenchmark make_dma_compute_benchmark(const CpuBaselineSample& baseline)
{
	DmaComputeBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kDmaComputeWorkloadLabel ||
	    baseline.program_word_count != kDmaComputeProgramWordCount ||
	    baseline.steps > kDmaComputeMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = baseline.workload;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.lane_count = kDmaComputeLaneCount;
	benchmark.element_bytes = kDmaComputeElementBytes;
	benchmark.vector_count = kDmaComputeVectorCount;
	benchmark.get_commands = kDmaComputeGetCommands;
	benchmark.put_commands = kDmaComputePutCommands;
	benchmark.input_bytes = kDmaComputeInputBytes;
	benchmark.output_bytes = kDmaComputeOutputBytes;
	benchmark.launch_units = kDmaComputeLaunchUnits;
	benchmark.input_transfer_units = dma_compute_transfer_units(benchmark.input_bytes);
	benchmark.output_transfer_units = dma_compute_transfer_units(benchmark.output_bytes);
	benchmark.dma_command_units =
	    static_cast<spu::u64>(kDmaComputeGetCommands) + kDmaComputePutCommands;
	benchmark.execution_units = baseline.steps;
	benchmark.total_units = benchmark.launch_units + benchmark.input_transfer_units +
	                        benchmark.output_transfer_units + benchmark.dma_command_units +
	                        benchmark.execution_units;
	if (benchmark.total_units > kDmaComputeMaxWorkUnits)
	{
		return DmaComputeBenchmark{};
	}
	return benchmark;
}

inline DmaComputeBenchmark run_dma_compute_benchmark(CpuBaselineBackend backend)
{
	return make_dma_compute_benchmark(run_cpu_baseline(make_dma_compute_cpu_workload(), backend));
}

inline bool dma_compute_benchmarks_equal(const DmaComputeBenchmark& left,
                                         const DmaComputeBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.lane_count == right.lane_count && left.element_bytes == right.element_bytes &&
	       left.vector_count == right.vector_count && left.get_commands == right.get_commands &&
	       left.put_commands == right.put_commands && left.input_bytes == right.input_bytes &&
	       left.output_bytes == right.output_bytes && left.launch_units == right.launch_units &&
	       left.input_transfer_units == right.input_transfer_units &&
	       left.output_transfer_units == right.output_transfer_units &&
	       left.dma_command_units == right.dma_command_units &&
	       left.execution_units == right.execution_units &&
	       left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline DmaComputeBenchmarkPair run_dma_compute_benchmark_pair()
{
	DmaComputeBenchmarkPair pair;
	const CpuBaselineWorkload workload = make_dma_compute_cpu_workload();
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(workload);
	pair.workload = workload.label;
	pair.interpreter = make_dma_compute_benchmark(cpu_pair.interpreter);
	pair.jit = make_dma_compute_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && dma_compute_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_dma_compute_benchmark_json(const DmaComputeBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"lanes\":" << benchmark.lane_count
	    << ",\"element_bytes\":" << benchmark.element_bytes
	    << ",\"vectors\":" << benchmark.vector_count
	    << ",\"get_commands\":" << benchmark.get_commands
	    << ",\"put_commands\":" << benchmark.put_commands
	    << ",\"input_bytes\":" << benchmark.input_bytes
	    << ",\"output_bytes\":" << benchmark.output_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"input_transfer\":" << benchmark.input_transfer_units
	    << ",\"output_transfer\":" << benchmark.output_transfer_units
	    << ",\"dma_commands\":" << benchmark.dma_command_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_dma_compute_benchmark_pair_json(const DmaComputeBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_dma_compute_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_dma_compute_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
