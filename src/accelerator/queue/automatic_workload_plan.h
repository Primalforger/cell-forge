#pragma once

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>

#include "../cache/workload_result_cache.h"
#include "../classifier/workload_classifier.h"
#include "../generation/cuda_safe_execution_gate.h"
#include "workload_execution_queue.h"

namespace cellforge {

inline constexpr std::uint64_t kAutomaticWorkloadPlanMinSamples = 2;

enum class AutomaticWorkloadBackend : std::uint8_t
{
	cpu,
	cuda,
	cuda_batch,
};

enum class AutomaticWorkloadPlanDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_metadata_mismatch,
	reject_fallback_required,
	reject_queue_decision,
	reject_unsafe_selection,
	reject_missing_persistent_data,
	select_cpu,
	select_cuda,
	select_cuda_batch,
};

struct AutomaticWorkloadPlanEvidence
{
	bool valid = false;
	WorkloadClassification classification{};
	WorkloadQueueState queue{};
	WorkloadResultCacheRecord persistent{};
	CudaSafeExecutionGate safety{};
};

struct AutomaticWorkloadPlan
{
	bool valid = false;
	AutomaticWorkloadPlanDecision decision = AutomaticWorkloadPlanDecision::reject_invalid_evidence;
	AutomaticWorkloadBackend backend = AutomaticWorkloadBackend::cpu;
	std::string workload;
	std::uint64_t program_digest = 0;
	WorkloadCategory category = WorkloadCategory::invalid_profile;
	WorkloadBackendAdvice advice = WorkloadBackendAdvice::reject_invalid_profile;
	std::uint64_t persistent_samples = 0;
	std::uint64_t queued_items = 0;
	std::uint64_t batch_count = 0;
	std::uint64_t cpu_cost_units = 0;
	std::uint64_t offload_cost_units = 0;
	std::uint64_t benefit_units = 0;
	bool cpu_fallback_preserved = false;
	bool offload_allowed = false;
};

inline bool operator==(const AutomaticWorkloadPlanEvidence& lhs,
                       const AutomaticWorkloadPlanEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.classification == rhs.classification &&
	       lhs.queue == rhs.queue && lhs.persistent == rhs.persistent && lhs.safety == rhs.safety;
}

inline bool operator==(const AutomaticWorkloadPlan& lhs, const AutomaticWorkloadPlan& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision && lhs.backend == rhs.backend &&
	       lhs.workload == rhs.workload && lhs.program_digest == rhs.program_digest &&
	       lhs.category == rhs.category && lhs.advice == rhs.advice &&
	       lhs.persistent_samples == rhs.persistent_samples &&
	       lhs.queued_items == rhs.queued_items && lhs.batch_count == rhs.batch_count &&
	       lhs.cpu_cost_units == rhs.cpu_cost_units &&
	       lhs.offload_cost_units == rhs.offload_cost_units &&
	       lhs.benefit_units == rhs.benefit_units &&
	       lhs.cpu_fallback_preserved == rhs.cpu_fallback_preserved &&
	       lhs.offload_allowed == rhs.offload_allowed;
}

inline std::string_view automatic_workload_backend_name(AutomaticWorkloadBackend backend)
{
	switch (backend)
	{
	case AutomaticWorkloadBackend::cpu:
		return "cpu_jit";
	case AutomaticWorkloadBackend::cuda:
		return "cuda";
	case AutomaticWorkloadBackend::cuda_batch:
		return "cuda_batch";
	}
	return "unknown";
}

inline std::string_view automatic_workload_plan_decision_name(AutomaticWorkloadPlanDecision decision)
{
	switch (decision)
	{
	case AutomaticWorkloadPlanDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case AutomaticWorkloadPlanDecision::reject_metadata_mismatch:
		return "reject_metadata_mismatch";
	case AutomaticWorkloadPlanDecision::reject_fallback_required:
		return "reject_fallback_required";
	case AutomaticWorkloadPlanDecision::reject_queue_decision:
		return "reject_queue_decision";
	case AutomaticWorkloadPlanDecision::reject_unsafe_selection:
		return "reject_unsafe_selection";
	case AutomaticWorkloadPlanDecision::reject_missing_persistent_data:
		return "reject_missing_persistent_data";
	case AutomaticWorkloadPlanDecision::select_cpu:
		return "select_cpu";
	case AutomaticWorkloadPlanDecision::select_cuda:
		return "select_cuda";
	case AutomaticWorkloadPlanDecision::select_cuda_batch:
		return "select_cuda_batch";
	}
	return "unknown";
}

inline bool automatic_workload_backend_from_advice(WorkloadBackendAdvice advice,
                                                    AutomaticWorkloadBackend& backend)
{
	switch (advice)
	{
	case WorkloadBackendAdvice::prefer_cpu:
		backend = AutomaticWorkloadBackend::cpu;
		return true;
	case WorkloadBackendAdvice::prefer_cuda:
		backend = AutomaticWorkloadBackend::cuda;
		return true;
	case WorkloadBackendAdvice::prefer_cuda_batch:
		backend = AutomaticWorkloadBackend::cuda_batch;
		return true;
	case WorkloadBackendAdvice::reject_invalid_profile:
		break;
	}
	return false;
}

inline bool automatic_workload_plan_metadata_matches(const AutomaticWorkloadPlanEvidence& evidence)
{
	if (evidence.persistent.workload != evidence.classification.workload ||
	    evidence.persistent.key.program_digest != evidence.classification.program_digest ||
	    evidence.safety.workload != evidence.classification.workload ||
	    evidence.safety.program_digest != evidence.classification.program_digest)
	{
		return false;
	}
	return true;
}

inline bool automatic_workload_plan_evidence_valid(const AutomaticWorkloadPlanEvidence& evidence)
{
	return evidence.valid && workload_classification_valid(evidence.classification) &&
	       evidence.queue.valid && workload_result_cache_record_valid(evidence.persistent) &&
	       automatic_workload_plan_metadata_matches(evidence);
}

inline bool automatic_workload_plan_queue_matches(const AutomaticWorkloadPlanEvidence& evidence,
                                                   AutomaticWorkloadBackend backend)
{
	if (backend == AutomaticWorkloadBackend::cpu)
	{
		return true;
	}
	return evidence.queue.decision == WorkloadQueueDecision::accept_work &&
	       evidence.queue.queued_items != 0 &&
	       (backend != AutomaticWorkloadBackend::cuda_batch || evidence.queue.batch_count != 0);
}

inline bool automatic_workload_plan_persistent_matches(const AutomaticWorkloadPlanEvidence& evidence,
                                                        AutomaticWorkloadBackend backend)
{
	const WorkloadResultCacheRecord& record = evidence.persistent;
	const CudaSafeExecutionGate& safety = evidence.safety;
	if (record.sample_count < kAutomaticWorkloadPlanMinSamples ||
	    record.best_backend != automatic_workload_backend_name(backend) ||
	    record.cpu_cost_units != safety.cpu_cost_units)
	{
		return false;
	}
	if (backend == AutomaticWorkloadBackend::cpu)
	{
		return record.cpu_cost_units <= record.offload_cost_units &&
		       record.cpu_cost_units <= record.batch_cost_units;
	}
	if (!safety.offload_allowed || safety.benefit_units == 0 ||
	    record.offload_cost_units != safety.offload_cost_units)
	{
		return false;
	}
	return backend != AutomaticWorkloadBackend::cuda_batch ||
	       record.batch_cost_units <= record.offload_cost_units;
}

inline AutomaticWorkloadPlan automatic_workload_plan_rejection(
    AutomaticWorkloadPlanDecision decision, const AutomaticWorkloadPlanEvidence& evidence)
{
	AutomaticWorkloadPlan plan;
	plan.decision = decision;
	plan.backend = AutomaticWorkloadBackend::cpu;
	plan.workload = evidence.classification.workload;
	plan.program_digest = evidence.classification.program_digest;
	plan.category = evidence.classification.category;
	plan.advice = evidence.classification.backend;
	plan.persistent_samples = evidence.persistent.sample_count;
	plan.queued_items = evidence.queue.queued_items;
	plan.batch_count = evidence.queue.batch_count;
	plan.cpu_cost_units = evidence.safety.cpu_cost_units;
	plan.offload_cost_units = evidence.safety.offload_cost_units;
	plan.benefit_units = evidence.safety.benefit_units;
	plan.cpu_fallback_preserved = evidence.safety.cpu_fallback_preserved;
	plan.offload_allowed = evidence.safety.offload_allowed;
	return plan;
}

inline AutomaticWorkloadPlan evaluate_automatic_workload_plan(
    const AutomaticWorkloadPlanEvidence& evidence)
{
	if (!automatic_workload_plan_evidence_valid(evidence))
	{
		return AutomaticWorkloadPlan{};
	}
	if (!automatic_workload_plan_metadata_matches(evidence))
	{
		return automatic_workload_plan_rejection(AutomaticWorkloadPlanDecision::reject_metadata_mismatch,
		                                         evidence);
	}
	if (!evidence.safety.cpu_fallback_preserved)
	{
		return automatic_workload_plan_rejection(AutomaticWorkloadPlanDecision::reject_fallback_required,
		                                         evidence);
	}

	AutomaticWorkloadBackend backend = AutomaticWorkloadBackend::cpu;
	if (!automatic_workload_backend_from_advice(evidence.classification.backend, backend))
	{
		return automatic_workload_plan_rejection(AutomaticWorkloadPlanDecision::reject_invalid_evidence,
		                                         evidence);
	}
	if (!automatic_workload_plan_queue_matches(evidence, backend))
	{
		return automatic_workload_plan_rejection(AutomaticWorkloadPlanDecision::reject_queue_decision,
		                                         evidence);
	}
	if (backend != AutomaticWorkloadBackend::cpu && !evidence.safety.offload_allowed)
	{
		return automatic_workload_plan_rejection(AutomaticWorkloadPlanDecision::reject_unsafe_selection,
		                                         evidence);
	}
	if (!automatic_workload_plan_persistent_matches(evidence, backend))
	{
		return automatic_workload_plan_rejection(
		    AutomaticWorkloadPlanDecision::reject_missing_persistent_data, evidence);
	}

	AutomaticWorkloadPlan plan =
	    automatic_workload_plan_rejection(AutomaticWorkloadPlanDecision::select_cpu, evidence);
	plan.valid = true;
	plan.backend = backend;
	switch (backend)
	{
	case AutomaticWorkloadBackend::cpu:
		plan.decision = AutomaticWorkloadPlanDecision::select_cpu;
		break;
	case AutomaticWorkloadBackend::cuda:
		plan.decision = AutomaticWorkloadPlanDecision::select_cuda;
		break;
	case AutomaticWorkloadBackend::cuda_batch:
		plan.decision = AutomaticWorkloadPlanDecision::select_cuda_batch;
		break;
	}
	return plan;
}

inline std::string automatic_workload_plan_json_escape(std::string_view value)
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

inline std::string to_automatic_workload_plan_json(const AutomaticWorkloadPlan& plan)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (plan.valid ? "true" : "false")
	    << ",\"decision\":\"" << automatic_workload_plan_decision_name(plan.decision)
	    << "\",\"backend\":\"" << automatic_workload_backend_name(plan.backend)
	    << "\",\"workload\":\"" << automatic_workload_plan_json_escape(plan.workload)
	    << "\",\"program_digest\":" << plan.program_digest
	    << ",\"classification\":\"" << workload_category_name(plan.category)
	    << "\",\"advice\":\"" << workload_backend_advice_name(plan.advice)
	    << "\",\"evidence\":{\"persistent_samples\":" << plan.persistent_samples
	    << ",\"queued_items\":" << plan.queued_items << ",\"batch_count\":" << plan.batch_count
	    << ",\"cpu_fallback_preserved\":" << (plan.cpu_fallback_preserved ? "true" : "false")
	    << ",\"offload_allowed\":" << (plan.offload_allowed ? "true" : "false")
	    << "},\"units\":{\"cpu\":" << plan.cpu_cost_units
	    << ",\"offload\":" << plan.offload_cost_units << ",\"benefit\":" << plan.benefit_units
	    << '}';
	return out.str();
}

}
