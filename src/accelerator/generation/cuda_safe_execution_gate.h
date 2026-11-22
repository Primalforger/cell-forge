#pragma once

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "../comparison/cuda_result_comparison.h"
#include "../cost/cuda_workload_cost_model.h"
#include "../fallback/experimental_workload_fallback.h"
#include "../generation/dynamic_kernel_generation_gate.h"

namespace cellforge {

inline constexpr std::size_t kCudaSafeExecutionMaxNameLength = 64;

enum class CudaSafeExecutionDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_metadata_mismatch,
	reject_backend_unavailable,
	reject_cpu_fallback_missing,
	reject_execution_evidence_incomplete,
	reject_result_mismatch,
	reject_fallback_required,
	reject_no_end_to_end_benefit,
	reject_dynamic_generation_not_justified,
	allow_eligible_offload,
};

struct CudaSafeExecutionEvidence
{
	bool valid = false;
	std::string workload;
	std::uint64_t program_digest = 0;
	bool backend_available = false;
	bool cpu_fallback_preserved = false;
	bool execution_evidence_complete = false;
	bool execution_evidence_deterministic = false;
	bool result_comparison_match = false;
	CudaOffloadEvaluation offload{};
	ExperimentalWorkloadFallback fallback{};
	DynamicKernelGenerationGate generation{};
	bool dynamic_generation_required = false;
};

struct CudaSafeExecutionGate
{
	bool valid = false;
	CudaSafeExecutionDecision decision = CudaSafeExecutionDecision::reject_invalid_evidence;
	std::string workload;
	std::uint64_t program_digest = 0;
	bool backend_available = false;
	bool cpu_fallback_preserved = false;
	bool execution_evidence_complete = false;
	bool execution_evidence_deterministic = false;
	bool result_comparison_match = false;
	bool dynamic_generation_required = false;
	bool offload_allowed = false;
	std::uint64_t cpu_cost_units = 0;
	std::uint64_t offload_cost_units = 0;
	std::uint64_t benefit_units = 0;
	CudaOffloadDecision offload_decision = CudaOffloadDecision::reject_invalid_sample;
	ExperimentalWorkloadFallbackDecision fallback_decision =
	    ExperimentalWorkloadFallbackDecision::force_cpu_invalid_evidence;
	DynamicKernelGenerationDecision generation_decision =
	    DynamicKernelGenerationDecision::reject_invalid_evidence;
};

inline bool operator==(const CudaSafeExecutionEvidence& lhs, const CudaSafeExecutionEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest &&
	       lhs.backend_available == rhs.backend_available &&
	       lhs.cpu_fallback_preserved == rhs.cpu_fallback_preserved &&
	       lhs.execution_evidence_complete == rhs.execution_evidence_complete &&
	       lhs.execution_evidence_deterministic == rhs.execution_evidence_deterministic &&
	       lhs.result_comparison_match == rhs.result_comparison_match &&
	       lhs.offload == rhs.offload && lhs.fallback == rhs.fallback &&
	       lhs.generation == rhs.generation &&
	       lhs.dynamic_generation_required == rhs.dynamic_generation_required;
}

inline bool operator==(const CudaSafeExecutionGate& lhs, const CudaSafeExecutionGate& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.workload == rhs.workload && lhs.program_digest == rhs.program_digest &&
	       lhs.backend_available == rhs.backend_available &&
	       lhs.cpu_fallback_preserved == rhs.cpu_fallback_preserved &&
	       lhs.execution_evidence_complete == rhs.execution_evidence_complete &&
	       lhs.execution_evidence_deterministic == rhs.execution_evidence_deterministic &&
	       lhs.result_comparison_match == rhs.result_comparison_match &&
	       lhs.dynamic_generation_required == rhs.dynamic_generation_required &&
	       lhs.offload_allowed == rhs.offload_allowed &&
	       lhs.cpu_cost_units == rhs.cpu_cost_units &&
	       lhs.offload_cost_units == rhs.offload_cost_units &&
	       lhs.benefit_units == rhs.benefit_units &&
	       lhs.offload_decision == rhs.offload_decision &&
	       lhs.fallback_decision == rhs.fallback_decision &&
	       lhs.generation_decision == rhs.generation_decision;
}

inline bool cuda_safe_execution_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kCudaSafeExecutionMaxNameLength;
}

inline bool cuda_safe_execution_metadata_matches(const CudaSafeExecutionEvidence& evidence)
{
	if (evidence.offload.workload != evidence.workload ||
	    evidence.offload.program_digest != evidence.program_digest ||
	    evidence.fallback.workload != evidence.workload ||
	    evidence.fallback.cpu_end_to_end_units != evidence.offload.cpu_total_units ||
	    evidence.fallback.selected_units != evidence.offload.offload_total_units)
	{
		return false;
	}
	return !evidence.dynamic_generation_required ||
	       evidence.generation.workload == evidence.workload;
}

inline bool cuda_safe_execution_evidence_valid(const CudaSafeExecutionEvidence& evidence)
{
	return evidence.valid && cuda_safe_execution_name_valid(evidence.workload) &&
	       evidence.program_digest != 0 && evidence.offload.valid && evidence.fallback.valid &&
	       cuda_safe_execution_metadata_matches(evidence);
}

inline CudaSafeExecutionEvidence make_cuda_safe_execution_evidence(
    std::string workload, std::uint64_t program_digest, bool backend_available,
    bool cpu_fallback_preserved, bool execution_evidence_complete,
    bool execution_evidence_deterministic, bool result_comparison_match,
    const CudaOffloadEvaluation& offload, const ExperimentalWorkloadFallback& fallback,
    const DynamicKernelGenerationGate& generation, bool dynamic_generation_required)
{
	CudaSafeExecutionEvidence evidence;
	evidence.workload = std::move(workload);
	evidence.program_digest = program_digest;
	evidence.backend_available = backend_available;
	evidence.cpu_fallback_preserved = cpu_fallback_preserved;
	evidence.execution_evidence_complete = execution_evidence_complete;
	evidence.execution_evidence_deterministic = execution_evidence_deterministic;
	evidence.result_comparison_match = result_comparison_match;
	evidence.offload = offload;
	evidence.fallback = fallback;
	evidence.generation = generation;
	evidence.dynamic_generation_required = dynamic_generation_required;
	evidence.valid = true;
	evidence.valid = cuda_safe_execution_evidence_valid(evidence);
	return evidence;
}

inline CudaSafeExecutionGate cuda_safe_execution_rejection(
    CudaSafeExecutionDecision decision, const CudaSafeExecutionEvidence& evidence)
{
	CudaSafeExecutionGate gate;
	gate.decision = decision;
	gate.workload = evidence.workload;
	gate.program_digest = evidence.program_digest;
	gate.backend_available = evidence.backend_available;
	gate.cpu_fallback_preserved = evidence.cpu_fallback_preserved;
	gate.execution_evidence_complete = evidence.execution_evidence_complete;
	gate.execution_evidence_deterministic = evidence.execution_evidence_deterministic;
	gate.result_comparison_match = evidence.result_comparison_match;
	gate.dynamic_generation_required = evidence.dynamic_generation_required;
	gate.cpu_cost_units = evidence.offload.cpu_total_units;
	gate.offload_cost_units = evidence.offload.offload_total_units;
	gate.offload_decision = evidence.offload.decision;
	gate.fallback_decision = evidence.fallback.decision;
	gate.generation_decision = evidence.generation.decision;
	return gate;
}

inline CudaSafeExecutionGate evaluate_cuda_safe_execution(
    const CudaSafeExecutionEvidence& evidence)
{
	if (!cuda_safe_execution_evidence_valid(evidence))
	{
		return CudaSafeExecutionGate{};
	}
	if (!cuda_safe_execution_metadata_matches(evidence))
	{
		return cuda_safe_execution_rejection(CudaSafeExecutionDecision::reject_metadata_mismatch,
		                                     evidence);
	}
	if (!evidence.backend_available)
	{
		return cuda_safe_execution_rejection(CudaSafeExecutionDecision::reject_backend_unavailable,
		                                     evidence);
	}
	if (!evidence.cpu_fallback_preserved)
	{
		return cuda_safe_execution_rejection(
		    CudaSafeExecutionDecision::reject_cpu_fallback_missing, evidence);
	}
	if (!evidence.execution_evidence_complete || !evidence.execution_evidence_deterministic)
	{
		return cuda_safe_execution_rejection(
		    CudaSafeExecutionDecision::reject_execution_evidence_incomplete, evidence);
	}
	if (!evidence.result_comparison_match)
	{
		return cuda_safe_execution_rejection(CudaSafeExecutionDecision::reject_result_mismatch,
		                                     evidence);
	}
	if (evidence.offload.decision != CudaOffloadDecision::allow_offload)
	{
		return cuda_safe_execution_rejection(
		    CudaSafeExecutionDecision::reject_no_end_to_end_benefit, evidence);
	}
	if (!evidence.fallback.offload_allowed || evidence.fallback.cpu_fallback ||
	    evidence.fallback.decision != ExperimentalWorkloadFallbackDecision::allow_verified_offload)
	{
		return cuda_safe_execution_rejection(CudaSafeExecutionDecision::reject_fallback_required,
		                                     evidence);
	}
	if (evidence.dynamic_generation_required &&
	    (!evidence.generation.valid ||
	     evidence.generation.decision !=
	         DynamicKernelGenerationDecision::allow_dynamic_generation_consideration))
	{
		return cuda_safe_execution_rejection(
		    CudaSafeExecutionDecision::reject_dynamic_generation_not_justified, evidence);
	}

	CudaSafeExecutionGate gate =
	    cuda_safe_execution_rejection(CudaSafeExecutionDecision::allow_eligible_offload, evidence);
	gate.valid = true;
	gate.offload_allowed = true;
	gate.benefit_units = evidence.offload.benefit_units;
	return gate;
}

inline std::string_view cuda_safe_execution_decision_name(CudaSafeExecutionDecision decision)
{
	switch (decision)
	{
	case CudaSafeExecutionDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case CudaSafeExecutionDecision::reject_metadata_mismatch:
		return "reject_metadata_mismatch";
	case CudaSafeExecutionDecision::reject_backend_unavailable:
		return "reject_backend_unavailable";
	case CudaSafeExecutionDecision::reject_cpu_fallback_missing:
		return "reject_cpu_fallback_missing";
	case CudaSafeExecutionDecision::reject_execution_evidence_incomplete:
		return "reject_execution_evidence_incomplete";
	case CudaSafeExecutionDecision::reject_result_mismatch:
		return "reject_result_mismatch";
	case CudaSafeExecutionDecision::reject_fallback_required:
		return "reject_fallback_required";
	case CudaSafeExecutionDecision::reject_no_end_to_end_benefit:
		return "reject_no_end_to_end_benefit";
	case CudaSafeExecutionDecision::reject_dynamic_generation_not_justified:
		return "reject_dynamic_generation_not_justified";
	case CudaSafeExecutionDecision::allow_eligible_offload:
		return "allow_eligible_offload";
	}
	return "unknown";
}

inline std::string cuda_safe_execution_json_escape(std::string_view value)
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

inline std::string to_cuda_safe_execution_json(const CudaSafeExecutionGate& gate)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (gate.valid ? "true" : "false")
	    << ",\"decision\":\"" << cuda_safe_execution_decision_name(gate.decision)
	    << "\",\"workload\":\"" << cuda_safe_execution_json_escape(gate.workload)
	    << "\",\"program_digest\":" << gate.program_digest
	    << ",\"backend\":{\"available\":" << (gate.backend_available ? "true" : "false")
	    << "},\"evidence\":{\"cpu_fallback_preserved\":"
	    << (gate.cpu_fallback_preserved ? "true" : "false") << ",\"execution_complete\":"
	    << (gate.execution_evidence_complete ? "true" : "false")
	    << ",\"execution_deterministic\":"
	    << (gate.execution_evidence_deterministic ? "true" : "false")
	    << ",\"result_match\":" << (gate.result_comparison_match ? "true" : "false")
	    << ",\"dynamic_generation_required\":"
	    << (gate.dynamic_generation_required ? "true" : "false")
	    << "},\"units\":{\"cpu\":" << gate.cpu_cost_units
	    << ",\"offload\":" << gate.offload_cost_units << ",\"benefit\":" << gate.benefit_units
	    << "},\"offload_allowed\":" << (gate.offload_allowed ? "true" : "false")
	    << ",\"decisions\":{\"offload\":\"" << cuda_offload_decision_name(gate.offload_decision)
	    << "\",\"fallback\":\"" << experimental_workload_fallback_decision_name(gate.fallback_decision)
	    << "\",\"generation\":\"" << dynamic_kernel_generation_decision_name(gate.generation_decision)
	    << "\"}}";
	return out.str();
}

}
