#pragma once

#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

#include "../comparison/cuda_result_comparison.h"

namespace cellforge {

inline constexpr std::uint64_t kCudaMaxCostPhaseUnits = 1000000;
inline constexpr std::uint64_t kCudaMaxCostTotalUnits = 4000000;

enum class CudaOffloadDecision : std::uint8_t
{
	reject_invalid_sample,
	reject_missing_comparison,
	reject_result_mismatch,
	reject_metadata_mismatch,
	reject_unprofitable_offload,
	allow_offload,
};

struct CudaCostSample
{
	bool valid = false;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t steps = 0;
	std::uint32_t signal = 0;
	std::uint64_t cpu_decode_units = 0;
	std::uint64_t cpu_execute_units = 0;
	std::uint64_t cpu_memory_units = 0;
	std::uint64_t launch_units = 0;
	std::uint64_t copy_units = 0;
	std::uint64_t synchronization_units = 0;
	std::uint64_t kernel_units = 0;
	std::uint64_t cpu_total_units = 0;
	std::uint64_t offload_total_units = 0;
};

struct CudaOffloadEvaluation
{
	bool valid = false;
	CudaOffloadDecision decision = CudaOffloadDecision::reject_invalid_sample;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t steps = 0;
	std::uint32_t signal = 0;
	std::uint64_t cpu_decode_units = 0;
	std::uint64_t cpu_execute_units = 0;
	std::uint64_t cpu_memory_units = 0;
	std::uint64_t launch_units = 0;
	std::uint64_t copy_units = 0;
	std::uint64_t synchronization_units = 0;
	std::uint64_t kernel_units = 0;
	std::uint64_t cpu_total_units = 0;
	std::uint64_t offload_total_units = 0;
	std::uint64_t benefit_units = 0;
};

inline bool operator==(const CudaCostSample& lhs, const CudaCostSample& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest && lhs.steps == rhs.steps &&
	       lhs.signal == rhs.signal && lhs.cpu_decode_units == rhs.cpu_decode_units &&
	       lhs.cpu_execute_units == rhs.cpu_execute_units &&
	       lhs.cpu_memory_units == rhs.cpu_memory_units && lhs.launch_units == rhs.launch_units &&
	       lhs.copy_units == rhs.copy_units &&
	       lhs.synchronization_units == rhs.synchronization_units &&
	       lhs.kernel_units == rhs.kernel_units && lhs.cpu_total_units == rhs.cpu_total_units &&
	       lhs.offload_total_units == rhs.offload_total_units;
}

inline bool operator==(const CudaOffloadEvaluation& lhs, const CudaOffloadEvaluation& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.workload == rhs.workload && lhs.program_digest == rhs.program_digest &&
	       lhs.steps == rhs.steps && lhs.signal == rhs.signal &&
	       lhs.cpu_decode_units == rhs.cpu_decode_units &&
	       lhs.cpu_execute_units == rhs.cpu_execute_units &&
	       lhs.cpu_memory_units == rhs.cpu_memory_units && lhs.launch_units == rhs.launch_units &&
	       lhs.copy_units == rhs.copy_units &&
	       lhs.synchronization_units == rhs.synchronization_units &&
	       lhs.kernel_units == rhs.kernel_units && lhs.cpu_total_units == rhs.cpu_total_units &&
	       lhs.offload_total_units == rhs.offload_total_units &&
	       lhs.benefit_units == rhs.benefit_units;
}

inline bool cuda_cost_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& out)
{
	if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs)
	{
		return false;
	}
	out = lhs + rhs;
	return true;
}

inline bool cuda_cost_totals(const CudaCostSample& sample, std::uint64_t& cpu_total,
                             std::uint64_t& offload_total)
{
	std::uint64_t cpu = 0;
	std::uint64_t offload = 0;
	if (!cuda_cost_add(sample.cpu_decode_units, sample.cpu_execute_units, cpu) ||
	    !cuda_cost_add(cpu, sample.cpu_memory_units, cpu) ||
	    !cuda_cost_add(sample.launch_units, sample.copy_units, offload) ||
	    !cuda_cost_add(offload, sample.synchronization_units, offload) ||
	    !cuda_cost_add(offload, sample.kernel_units, offload))
	{
		return false;
	}
	cpu_total = cpu;
	offload_total = offload;
	return true;
}

inline CudaCostSample make_cuda_cost_sample(
    const std::string& workload, std::uint64_t program_digest, std::uint64_t steps,
    std::uint32_t signal, std::uint64_t cpu_decode_units, std::uint64_t cpu_execute_units,
    std::uint64_t cpu_memory_units, std::uint64_t launch_units, std::uint64_t copy_units,
    std::uint64_t synchronization_units, std::uint64_t kernel_units)
{
	CudaCostSample sample;
	sample.valid = true;
	sample.workload = workload;
	sample.program_digest = program_digest;
	sample.steps = steps;
	sample.signal = signal;
	sample.cpu_decode_units = cpu_decode_units;
	sample.cpu_execute_units = cpu_execute_units;
	sample.cpu_memory_units = cpu_memory_units;
	sample.launch_units = launch_units;
	sample.copy_units = copy_units;
	sample.synchronization_units = synchronization_units;
	sample.kernel_units = kernel_units;
	if (!cuda_cost_totals(sample, sample.cpu_total_units, sample.offload_total_units))
	{
		return CudaCostSample{};
	}
	return sample;
}

inline bool cuda_cost_phase_valid(std::uint64_t units)
{
	return units <= kCudaMaxCostPhaseUnits;
}

inline bool cuda_cost_sample_valid(const CudaCostSample& sample)
{
	if (!sample.valid || sample.workload.empty() || sample.program_digest == 0 ||
	    sample.steps == 0 || sample.signal > 0x3fffu || sample.cpu_decode_units == 0 ||
	    sample.cpu_execute_units == 0 || sample.launch_units == 0 || sample.kernel_units == 0)
	{
		return false;
	}
	if (!cuda_cost_phase_valid(sample.cpu_decode_units) ||
	    !cuda_cost_phase_valid(sample.cpu_execute_units) ||
	    !cuda_cost_phase_valid(sample.cpu_memory_units) ||
	    !cuda_cost_phase_valid(sample.launch_units) || !cuda_cost_phase_valid(sample.copy_units) ||
	    !cuda_cost_phase_valid(sample.synchronization_units) ||
	    !cuda_cost_phase_valid(sample.kernel_units))
	{
		return false;
	}
	std::uint64_t cpu_total = 0;
	std::uint64_t offload_total = 0;
	if (!cuda_cost_totals(sample, cpu_total, offload_total) ||
	    cpu_total == 0 || cpu_total > kCudaMaxCostTotalUnits ||
	    offload_total == 0 || offload_total > kCudaMaxCostTotalUnits ||
	    sample.cpu_total_units != cpu_total || sample.offload_total_units != offload_total)
	{
		return false;
	}
	return true;
}

inline std::string_view cuda_offload_decision_name(CudaOffloadDecision decision)
{
	switch (decision)
	{
	case CudaOffloadDecision::reject_invalid_sample:
		return "reject_invalid_sample";
	case CudaOffloadDecision::reject_missing_comparison:
		return "reject_missing_comparison";
	case CudaOffloadDecision::reject_result_mismatch:
		return "reject_result_mismatch";
	case CudaOffloadDecision::reject_metadata_mismatch:
		return "reject_metadata_mismatch";
	case CudaOffloadDecision::reject_unprofitable_offload:
		return "reject_unprofitable_offload";
	case CudaOffloadDecision::allow_offload:
		return "allow_offload";
	}
	return "unknown";
}

inline CudaOffloadEvaluation make_cuda_offload_evaluation(CudaOffloadDecision decision,
                                                          const CudaCostSample& sample)
{
	CudaOffloadEvaluation evaluation;
	evaluation.valid = cuda_cost_sample_valid(sample);
	evaluation.decision = decision;
	evaluation.workload = sample.workload;
	evaluation.program_digest = sample.program_digest;
	evaluation.steps = sample.steps;
	evaluation.signal = sample.signal;
	evaluation.cpu_decode_units = sample.cpu_decode_units;
	evaluation.cpu_execute_units = sample.cpu_execute_units;
	evaluation.cpu_memory_units = sample.cpu_memory_units;
	evaluation.launch_units = sample.launch_units;
	evaluation.copy_units = sample.copy_units;
	evaluation.synchronization_units = sample.synchronization_units;
	evaluation.kernel_units = sample.kernel_units;
	evaluation.cpu_total_units = sample.cpu_total_units;
	evaluation.offload_total_units = sample.offload_total_units;
	if (decision == CudaOffloadDecision::allow_offload && evaluation.valid)
	{
		evaluation.benefit_units = evaluation.cpu_total_units - evaluation.offload_total_units;
	}
	return evaluation;
}

inline CudaOffloadEvaluation evaluate_cuda_offload(const CudaCostSample& sample,
                                                   const CudaResultComparison& comparison)
{
	if (!cuda_cost_sample_valid(sample))
	{
		return CudaOffloadEvaluation{};
	}
	if (!comparison.valid)
	{
		return make_cuda_offload_evaluation(CudaOffloadDecision::reject_missing_comparison, sample);
	}
	if (!comparison.match)
	{
		return make_cuda_offload_evaluation(CudaOffloadDecision::reject_result_mismatch, sample);
	}
	if (comparison.workload != sample.workload ||
	    comparison.program_digest != sample.program_digest || comparison.steps != sample.steps ||
	    comparison.signal != sample.signal)
	{
		return make_cuda_offload_evaluation(CudaOffloadDecision::reject_metadata_mismatch, sample);
	}
	if (sample.offload_total_units >= sample.cpu_total_units)
	{
		return make_cuda_offload_evaluation(CudaOffloadDecision::reject_unprofitable_offload,
		                                    sample);
	}
	return make_cuda_offload_evaluation(CudaOffloadDecision::allow_offload, sample);
}

inline std::string cuda_cost_json_escape(std::string_view value)
{
	std::string escaped;
	escaped.reserve(value.size());
	for (const char ch : value)
	{
		if (ch == '"' || ch == '\\')
		{
			escaped.push_back('\\');
		}
		escaped.push_back(ch);
	}
	return escaped;
}

inline std::string to_cuda_offload_evaluation_json(const CudaOffloadEvaluation& evaluation)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (evaluation.valid ? "true" : "false")
	    << ",\"decision\":\"" << cuda_offload_decision_name(evaluation.decision)
	    << "\",\"workload\":\"" << cuda_cost_json_escape(evaluation.workload)
	    << "\",\"program_digest\":" << evaluation.program_digest
	    << ",\"steps\":" << evaluation.steps << ",\"signal\":" << evaluation.signal
	    << ",\"costs\":{\"cpu_decode\":" << evaluation.cpu_decode_units
	    << ",\"cpu_execute\":" << evaluation.cpu_execute_units
	    << ",\"cpu_memory\":" << evaluation.cpu_memory_units
	    << ",\"launch\":" << evaluation.launch_units << ",\"copy\":" << evaluation.copy_units
	    << ",\"synchronization\":" << evaluation.synchronization_units
	    << ",\"kernel\":" << evaluation.kernel_units
	    << "},\"totals\":{\"cpu\":" << evaluation.cpu_total_units
	    << ",\"offload\":" << evaluation.offload_total_units
	    << "},\"benefit_units\":" << evaluation.benefit_units << '}';
	return out.str();
}

}
