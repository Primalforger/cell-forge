#pragma once

#include "matrix_vector_benchmark.h"
#include "spu_loop_benchmark.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

inline constexpr const char* kMultiProgramWorkloadLabel = "benchmark_e.multi_program";
inline constexpr std::size_t kMultiProgramCount = 3;
inline constexpr std::array<const char*, kMultiProgramCount> kMultiProgramSubworkloads = {
    kVectorAddWorkloadLabel,
    kSpuLoopWorkloadLabel,
    kMatrixVectorWorkloadLabel,
};
inline constexpr std::array<spu::u64, kMultiProgramCount> kMultiProgramProgramWordCounts = {
    kVectorAddProgramWordCount,
    kSpuLoopProgramWordCount,
    kMatrixVectorProgramWordCount,
};
inline constexpr std::array<spu::u64, kMultiProgramCount> kMultiProgramExpectedSteps = {
    kVectorAddProgramWordCount,
    kSpuLoopExpectedSteps,
    kMatrixVectorProgramWordCount,
};
inline constexpr spu::u64 kMultiProgramLaunchUnits = kVectorAddLaunchUnits;
inline constexpr spu::u64 kMultiProgramMaxWorkUnits = 128;

inline std::array<CpuBaselineWorkload, kMultiProgramCount> make_multi_program_cpu_workloads()
{
	return {
	    make_vector_add_cpu_workload(),
	    make_spu_loop_cpu_workload(),
	    make_matrix_vector_cpu_workload(),
	};
}

inline spu::u64 multi_program_transfer_units()
{
	const spu::u64 vector_add_input_bytes =
	    static_cast<spu::u64>(kVectorAddVectorCount) * kVectorAddLaneCount *
	    kVectorAddElementBytes;
	const spu::u64 vector_add_output_bytes =
	    static_cast<spu::u64>(kVectorAddLaneCount) * kVectorAddElementBytes;
	const spu::u64 matrix_bytes = static_cast<spu::u64>(kMatrixVectorRowCount) *
	                              kMatrixVectorColumnCount * kMatrixVectorLaneCount *
	                              kMatrixVectorElementBytes;
	const spu::u64 vector_bytes = static_cast<spu::u64>(kMatrixVectorColumnCount) *
	                              kMatrixVectorLaneCount * kMatrixVectorElementBytes;
	const spu::u64 output_bytes = static_cast<spu::u64>(kMatrixVectorRowCount) *
	                              kMatrixVectorLaneCount * kMatrixVectorElementBytes;
	return vector_add_transfer_units(vector_add_input_bytes) +
	       vector_add_transfer_units(vector_add_output_bytes) +
	       matrix_vector_transfer_units(matrix_bytes) +
	       matrix_vector_transfer_units(vector_bytes) +
	       matrix_vector_transfer_units(output_bytes) + spu_loop_transfer_units(0);
}

inline spu::u64 multi_program_iteration_units()
{
	return static_cast<spu::u64>(kSpuLoopIterationCount) * kSpuLoopBodyInstructionCount;
}

struct MultiProgramBenchmark
{
	bool valid = false;
	std::string workload = kMultiProgramWorkloadLabel;
	std::string backend;
	std::array<std::string, kMultiProgramCount> programs = {};
	std::array<CpuBaselineSample, kMultiProgramCount> baselines = {};
	spu::u32 program_count = 0;
	spu::u64 launch_units = 0;
	spu::u64 transfer_units = 0;
	spu::u64 iteration_units = 0;
	spu::u64 execution_units = 0;
	spu::u64 total_units = 0;
};

struct MultiProgramBenchmarkPair
{
	bool valid = false;
	bool match = false;
	std::string workload = kMultiProgramWorkloadLabel;
	MultiProgramBenchmark interpreter;
	MultiProgramBenchmark jit;
};

inline MultiProgramBenchmark make_multi_program_benchmark(
    const std::array<CpuBaselineSample, kMultiProgramCount>& samples)
{
	MultiProgramBenchmark benchmark;
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		if (!samples[i].valid || samples[i].workload != kMultiProgramSubworkloads[i] ||
		    samples[i].program_word_count != kMultiProgramProgramWordCounts[i] ||
		    samples[i].steps == 0)
		{
			return benchmark;
		}
		benchmark.programs[i] = samples[i].workload;
	}

	benchmark.valid = true;
	benchmark.backend = samples[0].backend;
	benchmark.baselines = samples;
	benchmark.program_count = static_cast<spu::u32>(kMultiProgramCount);
	benchmark.launch_units = static_cast<spu::u64>(kMultiProgramCount) * kMultiProgramLaunchUnits;
	benchmark.transfer_units = multi_program_transfer_units();
	benchmark.iteration_units = multi_program_iteration_units();
	for (const CpuBaselineSample& sample : samples)
	{
		benchmark.execution_units += sample.steps;
	}
	benchmark.total_units = benchmark.launch_units + benchmark.transfer_units +
	                        benchmark.iteration_units + benchmark.execution_units;
	if (benchmark.total_units > kMultiProgramMaxWorkUnits)
	{
		return MultiProgramBenchmark{};
	}
	return benchmark;
}

inline MultiProgramBenchmark run_multi_program_benchmark(CpuBaselineBackend backend)
{
	const std::array<CpuBaselineWorkload, kMultiProgramCount> workloads =
	    make_multi_program_cpu_workloads();
	std::array<CpuBaselineSample, kMultiProgramCount> samples = {};
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		samples[i] = run_cpu_baseline(workloads[i], backend);
	}
	return make_multi_program_benchmark(samples);
}

inline bool multi_program_benchmarks_equal(const MultiProgramBenchmark& left,
                                           const MultiProgramBenchmark& right)
{
	if (left.valid != right.valid || left.workload != right.workload ||
	    left.program_count != right.program_count ||
	    left.launch_units != right.launch_units ||
	    left.transfer_units != right.transfer_units ||
	    left.iteration_units != right.iteration_units ||
	    left.execution_units != right.execution_units || left.total_units != right.total_units)
	{
		return false;
	}
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		if (left.programs[i] != right.programs[i] ||
		    !cpu_baseline_samples_equal(left.baselines[i], right.baselines[i]))
		{
			return false;
		}
	}
	return true;
}

inline MultiProgramBenchmarkPair run_multi_program_benchmark_pair()
{
	MultiProgramBenchmarkPair pair;
	const std::array<CpuBaselineWorkload, kMultiProgramCount> workloads =
	    make_multi_program_cpu_workloads();
	std::array<CpuBaselinePair, kMultiProgramCount> pairs = {};
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		pairs[i] = run_cpu_baseline_pair(workloads[i]);
	}

	std::array<CpuBaselineSample, kMultiProgramCount> interpreter_samples = {};
	std::array<CpuBaselineSample, kMultiProgramCount> jit_samples = {};
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		interpreter_samples[i] = pairs[i].interpreter;
		jit_samples[i] = pairs[i].jit;
	}
	pair.interpreter = make_multi_program_benchmark(interpreter_samples);
	pair.jit = make_multi_program_benchmark(jit_samples);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && multi_program_benchmarks_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_multi_program_benchmark_json(const MultiProgramBenchmark& benchmark)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (benchmark.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(benchmark.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(benchmark.backend)
	    << "\",\"programs\":[";
	for (std::size_t i = 0; i < kMultiProgramCount; ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << "{\"label\":\"" << cpu_baseline_json_escape(benchmark.programs[i])
		    << "\",\"baseline\":" << to_cpu_baseline_sample_json(benchmark.baselines[i]) << '}';
	}
	out << "],\"work_units\":{\"launch\":" << benchmark.launch_units
	    << ",\"transfer\":" << benchmark.transfer_units
	    << ",\"iteration\":" << benchmark.iteration_units
	    << ",\"execution\":" << benchmark.execution_units
	    << ",\"total\":" << benchmark.total_units << '}';
	return out.str();
}

inline std::string to_multi_program_benchmark_pair_json(const MultiProgramBenchmarkPair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"interpreter\":" << to_multi_program_benchmark_json(pair.interpreter)
	    << ",\"jit\":" << to_multi_program_benchmark_json(pair.jit) << '}';
	return out.str();
}

}
