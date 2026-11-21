#pragma once

#include "vector_add_benchmark.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kSpuLoopWorkloadLabel = "benchmark_d.spu_loop";
inline constexpr spu::u32 kSpuLoopIterationCount = 4;
inline constexpr spu::u32 kSpuLoopSetupInstructionCount = 3;
inline constexpr spu::u32 kSpuLoopBodyInstructionCount = 4;
inline constexpr spu::u32 kSpuLoopInstructionBytes = 4;
inline constexpr spu::u32 kSpuLoopStopSignal = 42;
inline constexpr spu::u64 kSpuLoopMaxSteps = 24;
inline constexpr spu::u64 kSpuLoopExpectedSteps = 20;
inline constexpr spu::u64 kSpuLoopProgramWordCount = 8;
inline constexpr spu::u64 kSpuLoopLaunchUnits = kVectorAddLaunchUnits;
inline constexpr spu::u64 kSpuLoopMaxWorkUnits = 64;

inline CpuBaselineWorkload make_spu_loop_cpu_workload()
{
	CpuBaselineWorkload workload;
	workload.label = kSpuLoopWorkloadLabel;
	workload.load_address = 0x10000;
	workload.words = {
	    0x40800003u,
	    0x40800204u,
	    0x40800086u,
	    0x1c00c183u,
	    0x08010304u,
	    0x4c000205u,
	    0x217ffe85u,
	    kSpuLoopStopSignal,
	};
	workload.max_steps = kSpuLoopMaxSteps;
	return workload;
}

struct SpuLoopBenchmark
{
	bool valid = false;
	std::string workload = kSpuLoopWorkloadLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 iteration_count = 0;
	spu::u32 setup_instruction_count = 0;
	spu::u32 body_instruction_count = 0;
	spu::u64 program_bytes = 0;
	spu::u64 input_bytes = 0;
	spu::u64 output_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 iteration_units = 0;
	spu::u64 input_transfer_units = 0;
	spu::u64 output_transfer_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct SpuLoopBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kSpuLoopWorkloadLabel;
	SpuLoopBenchmark interpreter;
	SpuLoopBenchmark jit;
};

inline spu::u64 spu_loop_transfer_units(spu::u64 bytes)
{
	return vector_add_transfer_units(bytes);
}

inline SpuLoopBenchmark make_spu_loop_benchmark(const CpuBaselineSample& baseline)
{
	SpuLoopBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kSpuLoopWorkloadLabel ||
	    baseline.program_word_count != kSpuLoopProgramWordCount ||
	    baseline.steps > kSpuLoopMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = baseline.workload;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.iteration_count = kSpuLoopIterationCount;
	benchmark.setup_instruction_count = kSpuLoopSetupInstructionCount;
	benchmark.body_instruction_count = kSpuLoopBodyInstructionCount;
	benchmark.program_bytes = kSpuLoopProgramWordCount * kSpuLoopInstructionBytes;
	benchmark.input_bytes = 0;
	benchmark.output_bytes = 0;
	benchmark.launch_units = kSpuLoopLaunchUnits;
	benchmark.iteration_units = static_cast<spu::u64>(kSpuLoopIterationCount) *
	                            kSpuLoopBodyInstructionCount;
	benchmark.input_transfer_units = spu_loop_transfer_units(benchmark.input_bytes);
	benchmark.output_transfer_units = spu_loop_transfer_units(benchmark.output_bytes);
	benchmark.execution_units = baseline.steps;
	benchmark.total_units = benchmark.launch_units + benchmark.iteration_units +
	                        benchmark.input_transfer_units + benchmark.output_transfer_units +
	                        benchmark.execution_units;
	if (benchmark.total_units > kSpuLoopMaxWorkUnits)
	{
		return SpuLoopBenchmark{};
	}
	return benchmark;
}

inline SpuLoopBenchmark run_spu_loop_benchmark(CpuBaselineBackend backend)
{
	return make_spu_loop_benchmark(
	    run_cpu_baseline(make_spu_loop_cpu_workload(), backend));
}

inline bool spu_loop_benchmarks_equal(const SpuLoopBenchmark& left,
                                      const SpuLoopBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.iteration_count == right.iteration_count &&
	       left.setup_instruction_count == right.setup_instruction_count &&
	       left.body_instruction_count == right.body_instruction_count &&
	       left.program_bytes == right.program_bytes && left.input_bytes == right.input_bytes &&
	       left.output_bytes == right.output_bytes && left.launch_units == right.launch_units &&
	       left.iteration_units == right.iteration_units &&
	       left.input_transfer_units == right.input_transfer_units &&
	       left.output_transfer_units == right.output_transfer_units &&
	       left.execution_units == right.execution_units && left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline SpuLoopBenchmarkPair run_spu_loop_benchmark_pair()
{
	SpuLoopBenchmarkPair pair;
	const CpuBaselineWorkload workload = make_spu_loop_cpu_workload();
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(workload);
	pair.workload = workload.label;
	pair.interpreter = make_spu_loop_benchmark(cpu_pair.interpreter);
	pair.jit = make_spu_loop_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && spu_loop_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_spu_loop_benchmark_json(const SpuLoopBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"iterations\":" << benchmark.iteration_count
	    << ",\"setup_instructions\":" << benchmark.setup_instruction_count
	    << ",\"body_instructions\":" << benchmark.body_instruction_count
	    << ",\"program_bytes\":" << benchmark.program_bytes
	    << ",\"input_bytes\":" << benchmark.input_bytes
	    << ",\"output_bytes\":" << benchmark.output_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"iteration\":" << benchmark.iteration_units
	    << ",\"input_transfer\":" << benchmark.input_transfer_units
	    << ",\"output_transfer\":" << benchmark.output_transfer_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_spu_loop_benchmark_pair_json(const SpuLoopBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_spu_loop_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_spu_loop_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
