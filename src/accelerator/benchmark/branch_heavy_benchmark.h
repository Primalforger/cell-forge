#pragma once

#include "vector_add_benchmark.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kBranchHeavyWorkloadLabel = "benchmark_g.branch_heavy";
inline constexpr spu::u32 kBranchHeavyCounterInitial = 3;
inline constexpr spu::u32 kBranchHeavyAccumulatorStep = 2;
inline constexpr spu::u32 kBranchHeavyIterationCount = 3;
inline constexpr spu::u32 kBranchHeavyBranchInstructionCount = 4;
inline constexpr spu::u32 kBranchHeavyInstructionBytes = 4;
inline constexpr spu::u32 kBranchHeavyStopSignal = 42;
inline constexpr spu::u64 kBranchHeavyProgramWordCount = 10;
inline constexpr spu::u64 kBranchHeavyMaxSteps = 24;
inline constexpr spu::u64 kBranchHeavyExpectedSteps = 17;
inline constexpr spu::u64 kBranchHeavyLaunchUnits = kVectorAddLaunchUnits;
inline constexpr spu::u64 kBranchHeavyMaxWorkUnits = 32;

inline CpuBaselineWorkload make_branch_heavy_cpu_workload()
{
	CpuBaselineWorkload workload;
	workload.label = kBranchHeavyWorkloadLabel;
	workload.load_address = 0x10000;
	workload.words = {
	    0x40800183u,
	    0x40800004u,
	    0x40800085u,
	    0x1c008204u,
	    0x0800c283u,
	    0x4c000187u,
	    0x217ffe87u,
	    0x20000107u,
	    0x1c004204u,
	    kBranchHeavyStopSignal,
	};
	workload.max_steps = kBranchHeavyMaxSteps;
	return workload;
}

struct BranchHeavyBenchmark
{
	bool valid = false;
	std::string workload = kBranchHeavyWorkloadLabel;
	std::string backend;
	CpuBaselineSample baseline;
	spu::u32 counter_initial = 0;
	spu::u32 accumulator_step = 0;
	spu::u32 iteration_count = 0;
	spu::u32 branch_instruction_count = 0;
	spu::u64 program_bytes = 0;
	spu::u64 launch_units = 0;
	spu::u64 branch_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct BranchHeavyBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kBranchHeavyWorkloadLabel;
	BranchHeavyBenchmark interpreter;
	BranchHeavyBenchmark jit;
};

inline BranchHeavyBenchmark make_branch_heavy_benchmark(const CpuBaselineSample& baseline)
{
	BranchHeavyBenchmark benchmark;
	if (!baseline.valid || baseline.workload != kBranchHeavyWorkloadLabel ||
	    baseline.program_word_count != kBranchHeavyProgramWordCount ||
	    baseline.steps > kBranchHeavyMaxSteps)
	{
		return benchmark;
	}

	benchmark.valid = true;
	benchmark.workload = baseline.workload;
	benchmark.backend = baseline.backend;
	benchmark.baseline = baseline;
	benchmark.counter_initial = kBranchHeavyCounterInitial;
	benchmark.accumulator_step = kBranchHeavyAccumulatorStep;
	benchmark.iteration_count = kBranchHeavyIterationCount;
	benchmark.branch_instruction_count = kBranchHeavyBranchInstructionCount;
	benchmark.program_bytes = kBranchHeavyProgramWordCount * kBranchHeavyInstructionBytes;
	benchmark.launch_units = kBranchHeavyLaunchUnits;
	benchmark.branch_units = kBranchHeavyBranchInstructionCount;
	benchmark.execution_units = baseline.steps;
	benchmark.total_units = benchmark.launch_units + benchmark.branch_units +
	                        benchmark.execution_units;
	if (benchmark.total_units > kBranchHeavyMaxWorkUnits)
	{
		return BranchHeavyBenchmark{};
	}
	return benchmark;
}

inline BranchHeavyBenchmark run_branch_heavy_benchmark(CpuBaselineBackend backend)
{
	return make_branch_heavy_benchmark(run_cpu_baseline(make_branch_heavy_cpu_workload(), backend));
}

inline bool branch_heavy_benchmarks_equal(const BranchHeavyBenchmark& left,
                                          const BranchHeavyBenchmark& right)
{
	return left.valid == right.valid && left.workload == right.workload &&
	       left.counter_initial == right.counter_initial &&
	       left.accumulator_step == right.accumulator_step &&
	       left.iteration_count == right.iteration_count &&
	       left.branch_instruction_count == right.branch_instruction_count &&
	       left.program_bytes == right.program_bytes && left.launch_units == right.launch_units &&
	       left.branch_units == right.branch_units &&
	       left.execution_units == right.execution_units &&
	       left.total_units == right.total_units &&
	       cpu_baseline_samples_equal(left.baseline, right.baseline);
}

inline BranchHeavyBenchmarkPair run_branch_heavy_benchmark_pair()
{
	BranchHeavyBenchmarkPair pair;
	const CpuBaselineWorkload workload = make_branch_heavy_cpu_workload();
	const CpuBaselinePair cpu_pair = run_cpu_baseline_pair(workload);
	pair.workload = workload.label;
	pair.interpreter = make_branch_heavy_benchmark(cpu_pair.interpreter);
	pair.jit = make_branch_heavy_benchmark(cpu_pair.jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && branch_heavy_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_branch_heavy_benchmark_json(const BranchHeavyBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"shape\":{\"counter\":" << benchmark.counter_initial
	    << ",\"accumulator_step\":" << benchmark.accumulator_step
	    << ",\"iterations\":" << benchmark.iteration_count
	    << ",\"branch_instructions\":" << benchmark.branch_instruction_count
	    << ",\"program_bytes\":" << benchmark.program_bytes
	    << "},\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"branch\":" << benchmark.branch_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units
	    << "},\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baseline) << '}';
	return out.str();
}

inline std::string to_branch_heavy_benchmark_pair_json(const BranchHeavyBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_branch_heavy_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_branch_heavy_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
