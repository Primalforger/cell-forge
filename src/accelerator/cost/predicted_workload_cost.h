#pragma once

#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

#include "../classifier/workload_classifier.h"

namespace cellforge {

inline constexpr std::uint64_t kWorkloadCostMaxAccountUnits = 1000000;
inline constexpr std::uint64_t kWorkloadCostMaxTotalUnits = 4000000;
inline constexpr std::uint64_t kWorkloadCostCpuMemoryBytesPerUnit = 256;
inline constexpr std::uint64_t kWorkloadCostOffloadTransferBytesPerUnit = 64;
inline constexpr std::uint64_t kWorkloadCostSubmissionBaseUnits = 16;
inline constexpr std::uint64_t kWorkloadCostSubmissionTaskUnits = 2;

enum class WorkloadCostDecision : std::uint8_t
{
	reject_invalid_profile,
	reject_invalid_classification,
	reject_classifier_cpu,
	reject_no_benefit,
	allow_offload,
};

struct WorkloadCostAccounts
{
	std::uint64_t cpu_decode_units = 0;
	std::uint64_t cpu_execute_units = 0;
	std::uint64_t cpu_memory_units = 0;
	std::uint64_t cpu_total_units = 0;
	std::uint64_t offload_submission_units = 0;
	std::uint64_t offload_transfer_units = 0;
	std::uint64_t offload_kernel_units = 0;
	std::uint64_t offload_synchronization_units = 0;
	std::uint64_t offload_total_units = 0;
};

struct WorkloadCostEstimate
{
	bool valid = false;
	WorkloadCostDecision decision = WorkloadCostDecision::reject_invalid_profile;
	WorkloadCategory category = WorkloadCategory::invalid_profile;
	WorkloadBackendAdvice backend = WorkloadBackendAdvice::reject_invalid_profile;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t cpu_decode_units = 0;
	std::uint64_t cpu_execute_units = 0;
	std::uint64_t cpu_memory_units = 0;
	std::uint64_t cpu_total_units = 0;
	std::uint64_t offload_submission_units = 0;
	std::uint64_t offload_transfer_units = 0;
	std::uint64_t offload_kernel_units = 0;
	std::uint64_t offload_synchronization_units = 0;
	std::uint64_t offload_total_units = 0;
	std::uint64_t benefit_units = 0;
};

inline bool operator==(const WorkloadCostAccounts& lhs, const WorkloadCostAccounts& rhs)
{
	return lhs.cpu_decode_units == rhs.cpu_decode_units &&
	       lhs.cpu_execute_units == rhs.cpu_execute_units &&
	       lhs.cpu_memory_units == rhs.cpu_memory_units &&
	       lhs.cpu_total_units == rhs.cpu_total_units &&
	       lhs.offload_submission_units == rhs.offload_submission_units &&
	       lhs.offload_transfer_units == rhs.offload_transfer_units &&
	       lhs.offload_kernel_units == rhs.offload_kernel_units &&
	       lhs.offload_synchronization_units == rhs.offload_synchronization_units &&
	       lhs.offload_total_units == rhs.offload_total_units;
}

inline bool operator==(const WorkloadCostEstimate& lhs, const WorkloadCostEstimate& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision && lhs.category == rhs.category &&
	       lhs.backend == rhs.backend && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest &&
	       lhs.cpu_decode_units == rhs.cpu_decode_units &&
	       lhs.cpu_execute_units == rhs.cpu_execute_units &&
	       lhs.cpu_memory_units == rhs.cpu_memory_units &&
	       lhs.cpu_total_units == rhs.cpu_total_units &&
	       lhs.offload_submission_units == rhs.offload_submission_units &&
	       lhs.offload_transfer_units == rhs.offload_transfer_units &&
	       lhs.offload_kernel_units == rhs.offload_kernel_units &&
	       lhs.offload_synchronization_units == rhs.offload_synchronization_units &&
	       lhs.offload_total_units == rhs.offload_total_units &&
	       lhs.benefit_units == rhs.benefit_units;
}

inline bool workload_cost_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& out)
{
	if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs)
	{
		return false;
	}
	out = lhs + rhs;
	return true;
}

inline bool workload_cost_multiply(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& out)
{
	if (lhs != 0 && rhs > std::numeric_limits<std::uint64_t>::max() / lhs)
	{
		return false;
	}
	out = lhs * rhs;
	return true;
}

inline bool workload_cost_ceil_div(std::uint64_t value, std::uint64_t divisor, std::uint64_t& out)
{
	if (divisor == 0 || value > std::numeric_limits<std::uint64_t>::max() - (divisor - 1u))
	{
		return false;
	}
	out = (value + divisor - 1u) / divisor;
	return true;
}

inline bool workload_cost_add_weighted(std::uint64_t count, std::uint64_t weight,
                                       std::uint64_t& account)
{
	std::uint64_t contribution = 0;
	return workload_cost_multiply(count, weight, contribution) &&
	       workload_cost_add(account, contribution, account);
}

inline bool workload_cost_account_valid(std::uint64_t units)
{
	return units <= kWorkloadCostMaxAccountUnits;
}

inline bool workload_cost_classification_matches(const WorkloadProfile& profile,
                                                 const WorkloadClassification& classification)
{
	return classification.workload == profile.workload &&
	       classification.program_digest == profile.program_digest &&
	       classification.instruction_count == profile.instruction_count &&
	       classification.vector_instruction_count == profile.vector_instruction_count &&
	       classification.branch_instruction_count == profile.branch_instruction_count &&
	       classification.synchronization_instruction_count == profile.synchronization_instruction_count &&
	       classification.independent_task_count == profile.independent_task_count;
}

inline bool workload_cost_accounts(const WorkloadProfile& profile,
                                   const WorkloadClassification& classification,
                                   WorkloadCostAccounts& accounts)
{
	WorkloadCostAccounts result;
	result.cpu_decode_units = profile.instruction_count;
	if (!workload_cost_add_weighted(profile.scalar_instruction_count, 2u,
	                                result.cpu_execute_units) ||
	    !workload_cost_add_weighted(profile.vector_instruction_count, 6u,
	                                result.cpu_execute_units) ||
	    !workload_cost_add_weighted(profile.branch_instruction_count, 4u,
	                                result.cpu_execute_units) ||
	    !workload_cost_add_weighted(profile.memory_instruction_count, 3u,
	                                result.cpu_execute_units) ||
	    !workload_cost_add_weighted(profile.dma_instruction_count, 2u,
	                                result.cpu_execute_units) ||
	    !workload_cost_add_weighted(profile.synchronization_instruction_count, 5u,
	                                result.cpu_execute_units) ||
	    !workload_cost_add_weighted(profile.other_instruction_count, 1u,
	                                result.cpu_execute_units))
	{
		return false;
	}

	std::uint64_t cpu_memory_bytes = 0;
	if (!workload_cost_add(cpu_memory_bytes, profile.program_bytes, cpu_memory_bytes) ||
	    !workload_cost_add(cpu_memory_bytes, profile.input_bytes, cpu_memory_bytes) ||
	    !workload_cost_add(cpu_memory_bytes, profile.output_bytes, cpu_memory_bytes) ||
	    !workload_cost_add(cpu_memory_bytes, profile.local_store_bytes, cpu_memory_bytes) ||
	    !workload_cost_ceil_div(cpu_memory_bytes, kWorkloadCostCpuMemoryBytesPerUnit,
	                            result.cpu_memory_units))
	{
		return false;
	}

	std::uint64_t submission_units = 0;
	std::uint64_t submission_task_units = 0;
	if (!workload_cost_multiply(profile.independent_task_count,
	                            kWorkloadCostSubmissionTaskUnits, submission_task_units) ||
	    !workload_cost_add(kWorkloadCostSubmissionBaseUnits, submission_task_units,
	                       submission_units))
	{
		return false;
	}
	if (classification.backend == WorkloadBackendAdvice::prefer_cuda_batch)
	{
		if (classification.similar_workload_count == 0)
		{
			return false;
		}
		submission_units /= classification.similar_workload_count;
		if (submission_units == 0)
		{
			submission_units = 1;
		}
	}
	result.offload_submission_units = submission_units;

	std::uint64_t transfer_bytes = 0;
	if (!workload_cost_add(transfer_bytes, profile.program_bytes, transfer_bytes) ||
	    !workload_cost_add(transfer_bytes, profile.input_bytes, transfer_bytes) ||
	    !workload_cost_add(transfer_bytes, profile.output_bytes, transfer_bytes) ||
	    !workload_cost_ceil_div(transfer_bytes, kWorkloadCostOffloadTransferBytesPerUnit,
	                            result.offload_transfer_units))
	{
		return false;
	}

	if (!workload_cost_add_weighted(profile.scalar_instruction_count, 1u,
	                                result.offload_kernel_units) ||
	    !workload_cost_add_weighted(profile.vector_instruction_count, 1u,
	                                result.offload_kernel_units) ||
	    !workload_cost_add_weighted(profile.branch_instruction_count, 3u,
	                                result.offload_kernel_units) ||
	    !workload_cost_add_weighted(profile.memory_instruction_count, 1u,
	                                result.offload_kernel_units) ||
	    !workload_cost_add_weighted(profile.dma_instruction_count, 1u,
	                                result.offload_kernel_units) ||
	    !workload_cost_add_weighted(profile.other_instruction_count, 1u,
	                                result.offload_kernel_units) ||
	    !workload_cost_add_weighted(profile.synchronization_instruction_count, 4u,
	                                result.offload_synchronization_units))
	{
		return false;
	}

	if (!workload_cost_add(result.cpu_decode_units, result.cpu_execute_units,
	                       result.cpu_total_units) ||
	    !workload_cost_add(result.cpu_total_units, result.cpu_memory_units,
	                       result.cpu_total_units) ||
	    !workload_cost_add(result.offload_submission_units, result.offload_transfer_units,
	                       result.offload_total_units) ||
	    !workload_cost_add(result.offload_total_units, result.offload_kernel_units,
	                       result.offload_total_units) ||
	    !workload_cost_add(result.offload_total_units,
	                       result.offload_synchronization_units, result.offload_total_units))
	{
		return false;
	}

	if (!workload_cost_account_valid(result.cpu_decode_units) ||
	    !workload_cost_account_valid(result.cpu_execute_units) ||
	    !workload_cost_account_valid(result.cpu_memory_units) ||
	    !workload_cost_account_valid(result.cpu_total_units) ||
	    !workload_cost_account_valid(result.offload_submission_units) ||
	    !workload_cost_account_valid(result.offload_transfer_units) ||
	    !workload_cost_account_valid(result.offload_kernel_units) ||
	    !workload_cost_account_valid(result.offload_synchronization_units) ||
	    !workload_cost_account_valid(result.offload_total_units) ||
	    result.cpu_total_units > kWorkloadCostMaxTotalUnits ||
	    result.offload_total_units > kWorkloadCostMaxTotalUnits)
	{
		return false;
	}

	accounts = result;
	return true;
}

inline WorkloadCostEstimate make_workload_cost_estimate(WorkloadCostDecision decision,
                                                        const WorkloadProfile& profile,
                                                        const WorkloadClassification& classification,
                                                        const WorkloadCostAccounts& accounts)
{
	WorkloadCostEstimate estimate;
	estimate.valid = true;
	estimate.decision = decision;
	estimate.category = classification.category;
	estimate.backend = classification.backend;
	estimate.workload = profile.workload;
	estimate.program_digest = profile.program_digest;
	estimate.cpu_decode_units = accounts.cpu_decode_units;
	estimate.cpu_execute_units = accounts.cpu_execute_units;
	estimate.cpu_memory_units = accounts.cpu_memory_units;
	estimate.cpu_total_units = accounts.cpu_total_units;
	estimate.offload_submission_units = accounts.offload_submission_units;
	estimate.offload_transfer_units = accounts.offload_transfer_units;
	estimate.offload_kernel_units = accounts.offload_kernel_units;
	estimate.offload_synchronization_units = accounts.offload_synchronization_units;
	estimate.offload_total_units = accounts.offload_total_units;
	if (decision == WorkloadCostDecision::allow_offload)
	{
		estimate.benefit_units = accounts.cpu_total_units - accounts.offload_total_units;
	}
	return estimate;
}

inline WorkloadCostEstimate estimate_workload_cost(const WorkloadProfile& profile,
                                                   const WorkloadClassification& classification)
{
	if (!workload_profile_valid(profile))
	{
		return WorkloadCostEstimate{};
	}
	if (!workload_classification_valid(classification) ||
	    !workload_cost_classification_matches(profile, classification))
	{
		WorkloadCostEstimate estimate;
		estimate.decision = WorkloadCostDecision::reject_invalid_classification;
		return estimate;
	}

	WorkloadCostAccounts accounts;
	if (!workload_cost_accounts(profile, classification, accounts))
	{
		return WorkloadCostEstimate{};
	}

	if (classification.backend == WorkloadBackendAdvice::prefer_cpu)
	{
		return make_workload_cost_estimate(WorkloadCostDecision::reject_classifier_cpu, profile,
		                                   classification, accounts);
	}
	if (accounts.offload_total_units >= accounts.cpu_total_units)
	{
		return make_workload_cost_estimate(WorkloadCostDecision::reject_no_benefit, profile,
		                                   classification, accounts);
	}
	return make_workload_cost_estimate(WorkloadCostDecision::allow_offload, profile, classification,
	                                   accounts);
}

inline std::string_view workload_cost_decision_name(WorkloadCostDecision decision)
{
	switch (decision)
	{
	case WorkloadCostDecision::reject_invalid_profile:
		return "reject_invalid_profile";
	case WorkloadCostDecision::reject_invalid_classification:
		return "reject_invalid_classification";
	case WorkloadCostDecision::reject_classifier_cpu:
		return "reject_classifier_cpu";
	case WorkloadCostDecision::reject_no_benefit:
		return "reject_no_benefit";
	case WorkloadCostDecision::allow_offload:
		return "allow_offload";
	}
	return "unknown";
}

inline std::string workload_cost_json_escape(std::string_view value)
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

inline std::string to_workload_cost_estimate_json(const WorkloadCostEstimate& estimate)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (estimate.valid ? "true" : "false")
	    << ",\"decision\":\"" << workload_cost_decision_name(estimate.decision)
	    << "\",\"classification\":{\"category\":\"" << workload_category_name(estimate.category)
	    << "\",\"backend\":\"" << workload_backend_advice_name(estimate.backend)
	    << "\"},\"workload\":\"" << workload_cost_json_escape(estimate.workload)
	    << "\",\"program_digest\":" << estimate.program_digest
	    << ",\"cpu_costs\":{\"decode\":" << estimate.cpu_decode_units
	    << ",\"execute\":" << estimate.cpu_execute_units
	    << ",\"memory\":" << estimate.cpu_memory_units
	    << "},\"offload_costs\":{\"submission\":" << estimate.offload_submission_units
	    << ",\"transfer\":" << estimate.offload_transfer_units
	    << ",\"kernel\":" << estimate.offload_kernel_units
	    << ",\"synchronization\":" << estimate.offload_synchronization_units
	    << "},\"totals\":{\"cpu\":" << estimate.cpu_total_units
	    << ",\"offload\":" << estimate.offload_total_units
	    << "},\"benefit_units\":" << estimate.benefit_units << '}';
	return out.str();
}

}
