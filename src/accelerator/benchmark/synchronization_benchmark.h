#pragma once

#include "vector_add_benchmark.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kSynchronizationWorkloadLabel = "benchmark_h.synchronization";
inline constexpr spu::u32 kSynchronizationCounterInitial = 3;
inline constexpr spu::u32 kSynchronizationAccumulatorStep = 2;
inline constexpr spu::u32 kSynchronizationIterationCount = 3;
inline constexpr spu::u32 kSynchronizationSyncInstructionsPerIteration = 2;
inline constexpr spu::u32 kSynchronizationSyncInstructionCount = 6;
inline constexpr spu::u32 kSynchronizationBranchInstructionCount = 4;
inline constexpr spu::u32 kSynchronizationInstructionBytes = 4;
inline constexpr spu::u32 kSynchronizationStopSignal = 42;
inline constexpr spu::u64 kSynchronizationProgramWordCount = 12;
inline constexpr spu::u64 kSynchronizationMaxSteps = 32;
inline constexpr spu::u64 kSynchronizationExpectedSteps = 23;
inline constexpr spu::u64 kSynchronizationLaunchUnits = kVectorAddLaunchUnits;
inline constexpr spu::u64 kSynchronizationMaxWorkUnits = 48;

inline CpuBaselineWorkload make_synchronization_cpu_workload()
{
	CpuBaselineWorkload workload;
	workload.label = kSynchronizationWorkloadLabel;
	workload.load_address = 0x10000;
	workload.words = {
	    0x40800183u,
	    0x40800004u,
	    0x40800085u,
	    0x1c008204u,
	    0x0800c283u,
	    0x00400000u,
	    0x00600000u,
	    0x4c000187u,
	    0x217ffd87u,
	    0x20000107u,
	    0x1c004204u,
	    kSynchronizationStopSignal,
	};
	workload.max_steps = kSynchronizationMaxSteps;
	return workload;
}

struct SynchronizationBenchmark
{
	bool valid = false;
	std::string workload = kSynchronizationWorkloadLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 counter_initial = 0;
	spu::u32 accumulator_step = 0;
	spu::u32 iteration_count = 0;
	spu::u32 sync_instruction_count = 0;
	spu::u32 branch_instruction_count = 0;
	spu::u64 program_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 sync_units = 0;
	spu::u64 branch_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct SynchronizationBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kSynchronizationWorkloadLabel;
	SynchronizationBenchmark interpreter;
	SynchronizationBenchmark jit;
};

inline SynchronizationBenchmark make_synchronization_benchmark(const CpuBaselineSample& baseline)
{
	SynchronizationBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kSynchronizationWorkloadLabel ||
	    baseline.program_word_count != kSynchronizationProgramWordCount ||
	    baseline.steps > kSynchronizationMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = baseline.workload;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.counter_initial = kSynchronizationCounterInitial;
	benchmark.accumulator_step = kSynchronizationAccumulatorStep;
	benchmark.iteration_count = kSynchronizationIterationCount;
	benchmark.sync_instruction_count = kSynchronizationSyncInstructionCount;
	benchmark.branch_instruction_count = kSynchronizationBranchInstructionCount;
	benchmark.program_bytes = kSynchronizationProgramWordCount * kSynchronizationInstructionBytes;
	benchmark.launch_units = kSynchronizationLaunchUnits;
	benchmark.sync_units = kSynchronizationSyncInstructionCount;
	benchmark.branch_units = kSynchronizationBranchInstructionCount;
	benchmark.execution_units = baseline.steps;
	benchmark.total_units = benchmark.launch_units + benchmark.sync_units +
	                        benchmark.branch_units + benchmark.execution_units;
	if (benchmark.total_units > kSynchronizationMaxWorkUnits)
	{
		return SynchronizationBenchmark{};
	}
	return benchmark;
}

inline SynchronizationBenchmark run_synchronization_benchmark(CpuBaselineBackend backend)
{
	return make_synchronization_benchmark(
	    run_cpu_baseline(make_synchronization_cpu_workload(), backend));
}

inline bool synchronization_benchmarks_equal(const SynchronizationBenchmark& left,
                                             const SynchronizationBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.counter_initial == right.counter_initial &&
	       left.accumulator_step == right.accumulator_step &&
	       left.iteration_count == right.iteration_count &&
	       left.sync_instruction_count == right.sync_instruction_count &&
	       left.branch_instruction_count == right.branch_instruction_count &&
	       left.program_bytes == right.program_bytes && left.launch_units == right.launch_units &&
	       left.sync_units == right.sync_units && left.branch_units == right.branch_units &&
	       left.execution_units == right.execution_units &&
	       left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline SynchronizationBenchmarkPair run_synchronization_benchmark_pair()
{
	SynchronizationBenchmarkPair pair;
	const CpuBaselineWorkload workload = make_synchronization_cpu_workload();
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(workload);
	pair.workload = workload.label;
	pair.interpreter = make_synchronization_benchmark(cpu_pair.interpreter);
	pair.jit = make_synchronization_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && synchronization_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_synchronization_benchmark_json(const SynchronizationBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"counter\":" << benchmark.counter_initial
	    << ",\"accumulator_step\":" << benchmark.accumulator_step
	    << ",\"iterations\":" << benchmark.iteration_count
	    << ",\"sync_instructions\":" << benchmark.sync_instruction_count
	    << ",\"branch_instructions\":" << benchmark.branch_instruction_count
	    << ",\"program_bytes\":" << benchmark.program_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"sync\":" << benchmark.sync_units << ",\"branch\":" << benchmark.branch_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_synchronization_benchmark_pair_json(const SynchronizationBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_synchronization_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_synchronization_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
