#pragma once

#include "vector_add_benchmark.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kKernelShapeWorkloadLabel = "benchmark_i.kernel_shape";
inline constexpr const char* kKernelShapeSourceLabel = "handwritten_vector_add";
inline constexpr spu::u32 kKernelShapeBlockCount = 2;
inline constexpr spu::u32 kKernelShapeThreadsPerBlock = 4;
inline constexpr spu::u32 kKernelShapeElementsPerThread = 1;
inline constexpr spu::u32 kKernelShapeLaneCount = kVectorAddLaneCount;
inline constexpr spu::u32 kKernelShapeElementBytes = kVectorAddElementBytes;
inline constexpr spu::u32 kKernelShapeVectorCount = kVectorAddVectorCount;
inline constexpr spu::u64 kKernelShapeMaxSteps = kVectorAddMaxSteps;
inline constexpr spu::u64 kKernelShapeMaxWorkUnits = 64;

inline CpuBaselineWorkload make_kernel_shape_cpu_workload()
{
	return make_vector_add_cpu_workload();
}

struct KernelShapeBenchmark
{
	bool valid = false;
	std::string workload = kKernelShapeWorkloadLabel;
	std::string source = kKernelShapeSourceLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 block_count = 0;
	spu::u32 threads_per_block = 0;
	spu::u32 total_threads = 0;
	spu::u32 elements_per_thread = 0;
	spu::u32 total_elements = 0;
	spu::u32 element_bytes = 0;
	spu::u64 input_bytes = 0;
	spu::u64 output_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 input_transfer_units = 0;
	spu::u64 output_transfer_units = 0;
	spu::u64 block_units = 0;
	spu::u64 thread_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct KernelShapeBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kKernelShapeWorkloadLabel;
	KernelShapeBenchmark interpreter;
	KernelShapeBenchmark jit;
};

inline KernelShapeBenchmark make_kernel_shape_benchmark(const CpuBaselineSample& baseline)
{
	KernelShapeBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kVectorAddWorkloadLabel ||
	    baseline.program_word_count != kVectorAddProgramWordCount ||
	    baseline.steps > kKernelShapeMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = kKernelShapeWorkloadLabel;
	benchmark.source = kKernelShapeSourceLabel;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.block_count = kKernelShapeBlockCount;
	benchmark.threads_per_block = kKernelShapeThreadsPerBlock;
	benchmark.total_threads = kKernelShapeBlockCount * kKernelShapeThreadsPerBlock;
	benchmark.elements_per_thread = kKernelShapeElementsPerThread;
	benchmark.total_elements = benchmark.total_threads * benchmark.elements_per_thread;
	benchmark.element_bytes = kKernelShapeElementBytes;
	benchmark.input_bytes = static_cast<spu::u64>(kKernelShapeVectorCount) *
	                        kKernelShapeLaneCount * kKernelShapeElementBytes;
	benchmark.output_bytes = static_cast<spu::u64>(kKernelShapeLaneCount) *
	                         kKernelShapeElementBytes;
	benchmark.launch_units = kVectorAddLaunchUnits;
	benchmark.input_transfer_units = vector_add_transfer_units(benchmark.input_bytes);
	benchmark.output_transfer_units = vector_add_transfer_units(benchmark.output_bytes);
	benchmark.block_units = kKernelShapeBlockCount;
	benchmark.thread_units = benchmark.total_threads;
	benchmark.execution_units = baseline.steps * kKernelShapeBlockCount;
	benchmark.total_units = benchmark.launch_units + benchmark.input_transfer_units +
	                        benchmark.output_transfer_units + benchmark.block_units +
	                        benchmark.thread_units + benchmark.execution_units;
	if (benchmark.total_units > kKernelShapeMaxWorkUnits)
	{
		return KernelShapeBenchmark{};
	}
	return benchmark;
}

inline KernelShapeBenchmark run_kernel_shape_benchmark(CpuBaselineBackend backend)
{
	return make_kernel_shape_benchmark(
	    run_cpu_baseline(make_kernel_shape_cpu_workload(), backend));
}

inline bool kernel_shape_benchmarks_equal(const KernelShapeBenchmark& left,
                                          const KernelShapeBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.source == right.source && left.block_count == right.block_count &&
	       left.threads_per_block == right.threads_per_block &&
	       left.total_threads == right.total_threads &&
	       left.elements_per_thread == right.elements_per_thread &&
	       left.total_elements == right.total_elements &&
	       left.element_bytes == right.element_bytes && left.input_bytes == right.input_bytes &&
	       left.output_bytes == right.output_bytes && left.launch_units == right.launch_units &&
	       left.input_transfer_units == right.input_transfer_units &&
	       left.output_transfer_units == right.output_transfer_units &&
	       left.block_units == right.block_units && left.thread_units == right.thread_units &&
	       left.execution_units == right.execution_units &&
	       left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline KernelShapeBenchmarkPair run_kernel_shape_benchmark_pair()
{
	KernelShapeBenchmarkPair pair;
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(make_kernel_shape_cpu_workload());
	pair.workload = kKernelShapeWorkloadLabel;
	pair.interpreter = make_kernel_shape_benchmark(cpu_pair.interpreter);
	pair.jit = make_kernel_shape_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && kernel_shape_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_kernel_shape_benchmark_json(const KernelShapeBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"source\":\"" << cpu_baseline_json_escape(benchmark.source)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"blocks\":" << benchmark.block_count
	    << ",\"threads_per_block\":" << benchmark.threads_per_block
	    << ",\"threads\":" << benchmark.total_threads
	    << ",\"elements_per_thread\":" << benchmark.elements_per_thread
	    << ",\"elements\":" << benchmark.total_elements
	    << ",\"element_bytes\":" << benchmark.element_bytes
	    << ",\"input_bytes\":" << benchmark.input_bytes
	    << ",\"output_bytes\":" << benchmark.output_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"input_transfer\":" << benchmark.input_transfer_units
	    << ",\"output_transfer\":" << benchmark.output_transfer_units
	    << ",\"block\":" << benchmark.block_units
	    << ",\"thread\":" << benchmark.thread_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_kernel_shape_benchmark_pair_json(const KernelShapeBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_kernel_shape_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_kernel_shape_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
