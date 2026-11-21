#pragma once

#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

#include "../profile/workload_profile.h"

namespace cellforge {

inline constexpr std::uint64_t kWorkloadClassShortInstructionLimit = 32;
inline constexpr std::uint64_t kWorkloadClassBranchDensityThresholdPercent = 10;
inline constexpr std::uint64_t kWorkloadClassSynchronizationDensityThresholdPercent = 10;
inline constexpr std::uint64_t kWorkloadClassVectorDensityThresholdPercent = 50;
inline constexpr std::uint64_t kWorkloadClassDataParallelTaskMinimum = 4;
inline constexpr std::uint64_t kWorkloadClassBatchSimilarityMinimum = 4;
inline constexpr std::uint64_t kWorkloadClassMaxSimilarWorkloads = 65536;

enum class WorkloadCategory : std::uint8_t
{
	invalid_profile,
	short_workload,
	branch_heavy,
	synchronization_heavy,
	data_parallel,
	general,
};

enum class WorkloadBackendAdvice : std::uint8_t
{
	reject_invalid_profile,
	prefer_cpu,
	prefer_cuda,
	prefer_cuda_batch,
};

struct WorkloadClassificationContext
{
	bool valid = false;
	WorkloadProfile profile;
	std::uint64_t similar_workload_count = 0;
};

struct WorkloadClassification
{
	bool valid = false;
	WorkloadCategory category = WorkloadCategory::invalid_profile;
	WorkloadBackendAdvice backend = WorkloadBackendAdvice::reject_invalid_profile;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t instruction_count = 0;
	std::uint64_t vector_instruction_count = 0;
	std::uint64_t branch_instruction_count = 0;
	std::uint64_t synchronization_instruction_count = 0;
	std::uint64_t branch_density_percent = 0;
	std::uint64_t synchronization_density_percent = 0;
	std::uint64_t vector_density_percent = 0;
	std::uint64_t independent_task_count = 0;
	std::uint64_t similar_workload_count = 0;
};

inline bool operator==(const WorkloadClassificationContext& lhs,
                       const WorkloadClassificationContext& rhs)
{
	return lhs.valid == rhs.valid && lhs.profile == rhs.profile &&
	       lhs.similar_workload_count == rhs.similar_workload_count;
}

inline bool operator==(const WorkloadClassification& lhs, const WorkloadClassification& rhs)
{
	return lhs.valid == rhs.valid && lhs.category == rhs.category && lhs.backend == rhs.backend &&
	       lhs.workload == rhs.workload && lhs.program_digest == rhs.program_digest &&
	       lhs.instruction_count == rhs.instruction_count &&
	       lhs.vector_instruction_count == rhs.vector_instruction_count &&
	       lhs.branch_instruction_count == rhs.branch_instruction_count &&
	       lhs.synchronization_instruction_count == rhs.synchronization_instruction_count &&
	       lhs.branch_density_percent == rhs.branch_density_percent &&
	       lhs.synchronization_density_percent == rhs.synchronization_density_percent &&
	       lhs.vector_density_percent == rhs.vector_density_percent &&
	       lhs.independent_task_count == rhs.independent_task_count &&
	       lhs.similar_workload_count == rhs.similar_workload_count;
}

inline WorkloadClassificationContext make_workload_classification_context(
    const WorkloadProfile& profile, std::uint64_t similar_workload_count)
{
	WorkloadClassificationContext context;
	context.valid = true;
	context.profile = profile;
	context.similar_workload_count = similar_workload_count;
	return context;
}

inline bool workload_classification_context_valid(const WorkloadClassificationContext& context)
{
	return context.valid && workload_profile_valid(context.profile) &&
	       context.similar_workload_count > 0 &&
	       context.similar_workload_count <= kWorkloadClassMaxSimilarWorkloads;
}

inline bool workload_density_percent(std::uint64_t count, std::uint64_t total,
                                     std::uint64_t& density)
{
	if (total == 0 || count > total || count > std::numeric_limits<std::uint64_t>::max() / 100u)
	{
		return false;
	}
	density = count * 100u / total;
	return true;
}

inline bool workload_is_short(std::uint64_t instruction_count)
{
	return instruction_count > 0 && instruction_count <= kWorkloadClassShortInstructionLimit;
}

inline bool workload_is_branch_heavy(std::uint64_t branch_density_percent)
{
	return branch_density_percent >= kWorkloadClassBranchDensityThresholdPercent;
}

inline bool workload_is_synchronization_heavy(std::uint64_t synchronization_density_percent)
{
	return synchronization_density_percent >= kWorkloadClassSynchronizationDensityThresholdPercent;
}

inline bool workload_is_data_parallel(std::uint64_t vector_density_percent,
                                      std::uint64_t independent_task_count)
{
	return vector_density_percent >= kWorkloadClassVectorDensityThresholdPercent &&
	       independent_task_count >= kWorkloadClassDataParallelTaskMinimum;
}

inline std::string_view workload_category_name(WorkloadCategory category)
{
	switch (category)
	{
	case WorkloadCategory::invalid_profile:
		return "invalid_profile";
	case WorkloadCategory::short_workload:
		return "short_workload";
	case WorkloadCategory::branch_heavy:
		return "branch_heavy";
	case WorkloadCategory::synchronization_heavy:
		return "synchronization_heavy";
	case WorkloadCategory::data_parallel:
		return "data_parallel";
	case WorkloadCategory::general:
		return "general";
	}
	return "unknown";
}

inline std::string_view workload_backend_advice_name(WorkloadBackendAdvice backend)
{
	switch (backend)
	{
	case WorkloadBackendAdvice::reject_invalid_profile:
		return "reject_invalid_profile";
	case WorkloadBackendAdvice::prefer_cpu:
		return "prefer_cpu";
	case WorkloadBackendAdvice::prefer_cuda:
		return "prefer_cuda";
	case WorkloadBackendAdvice::prefer_cuda_batch:
		return "prefer_cuda_batch";
	}
	return "unknown";
}

inline WorkloadClassification classify_workload(const WorkloadClassificationContext& context)
{
	if (!workload_classification_context_valid(context))
	{
		return WorkloadClassification{};
	}

	const WorkloadProfile& profile = context.profile;
	std::uint64_t branch_density = 0;
	std::uint64_t synchronization_density = 0;
	std::uint64_t vector_density = 0;
	if (!workload_density_percent(profile.branch_instruction_count, profile.instruction_count,
	                              branch_density) ||
	    !workload_density_percent(profile.synchronization_instruction_count, profile.instruction_count,
	                              synchronization_density) ||
	    !workload_density_percent(profile.vector_instruction_count, profile.instruction_count,
	                              vector_density))
	{
		return WorkloadClassification{};
	}

	WorkloadClassification classification;
	classification.valid = true;
	classification.workload = profile.workload;
	classification.program_digest = profile.program_digest;
	classification.instruction_count = profile.instruction_count;
	classification.vector_instruction_count = profile.vector_instruction_count;
	classification.branch_instruction_count = profile.branch_instruction_count;
	classification.synchronization_instruction_count = profile.synchronization_instruction_count;
	classification.branch_density_percent = branch_density;
	classification.synchronization_density_percent = synchronization_density;
	classification.vector_density_percent = vector_density;
	classification.independent_task_count = profile.independent_task_count;
	classification.similar_workload_count = context.similar_workload_count;

	if (workload_is_short(profile.instruction_count))
	{
		classification.category = WorkloadCategory::short_workload;
		classification.backend = WorkloadBackendAdvice::prefer_cpu;
	}
	else if (workload_is_branch_heavy(branch_density))
	{
		classification.category = WorkloadCategory::branch_heavy;
		classification.backend = WorkloadBackendAdvice::prefer_cpu;
	}
	else if (workload_is_synchronization_heavy(synchronization_density))
	{
		classification.category = WorkloadCategory::synchronization_heavy;
		classification.backend = WorkloadBackendAdvice::prefer_cpu;
	}
	else if (workload_is_data_parallel(vector_density, profile.independent_task_count))
	{
		classification.category = WorkloadCategory::data_parallel;
		classification.backend =
		    context.similar_workload_count >= kWorkloadClassBatchSimilarityMinimum
		        ? WorkloadBackendAdvice::prefer_cuda_batch
		        : WorkloadBackendAdvice::prefer_cuda;
	}
	else
	{
		classification.category = WorkloadCategory::general;
		classification.backend = WorkloadBackendAdvice::prefer_cpu;
	}
	return classification;
}

inline bool workload_classification_valid(const WorkloadClassification& classification)
{
	return classification.valid &&
	       classification.category != WorkloadCategory::invalid_profile &&
	       classification.backend != WorkloadBackendAdvice::reject_invalid_profile;
}

inline std::string workload_classification_json_escape(std::string_view value)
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

inline std::string to_workload_classification_json(const WorkloadClassification& classification)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (classification.valid ? "true" : "false")
	    << ",\"category\":\"" << workload_category_name(classification.category)
	    << "\",\"backend\":\"" << workload_backend_advice_name(classification.backend)
	    << "\",\"workload\":\""
	    << workload_classification_json_escape(classification.workload)
	    << "\",\"program_digest\":" << classification.program_digest
	    << ",\"instruction_mix\":{\"total\":" << classification.instruction_count
	    << ",\"vector\":" << classification.vector_instruction_count
	    << ",\"branch\":" << classification.branch_instruction_count
	    << ",\"synchronization\":" << classification.synchronization_instruction_count
	    << "},\"densities_percent\":{\"branch\":" << classification.branch_density_percent
	    << ",\"synchronization\":" << classification.synchronization_density_percent
	    << ",\"vector\":" << classification.vector_density_percent
	    << "},\"independent_tasks\":" << classification.independent_task_count
	    << ",\"similar_workloads\":" << classification.similar_workload_count << '}';
	return out.str();
}

}
