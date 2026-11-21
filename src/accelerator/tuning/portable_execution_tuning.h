#pragma once

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "../adapter/specialized_adapter_eligibility.h"

namespace cellforge {

inline constexpr std::size_t kPortableTuningMaxNameLength = 64;
inline constexpr std::uint64_t kPortableTuningMaxSamples = 4096;
inline constexpr std::uint64_t kPortableTuningMaxUnits = 1000000000ull;
inline constexpr std::uint64_t kPortableTuningMaxStreams = 8;
inline constexpr std::uint64_t kPortableTuningMaxBatchSize = 16;
inline constexpr std::uint64_t kPortableTuningMaxResidentLimit = 16;
inline constexpr std::uint64_t kPortableTuningBenefitUnitsPerStream = 10;
inline constexpr std::uint64_t kPortableTuningBenefitUnitsPerBatchLevel = 5;
inline constexpr std::uint64_t kPortableTuningTransferUnitsPerResident = 20000;

enum class PortableTuningDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_evidence_mismatch,
	reject_ineligible_adapter,
	accept_portable_plan,
};

struct PortableTuningEvidence
{
	bool valid = false;
	std::string workload;
	std::string adapter;
	std::uint64_t program_digest = 0;
	std::uint64_t profile_digest = 0;
	std::uint64_t comparison_digest = 0;
	std::uint64_t result_digest = 0;
	std::uint64_t hardware_hash = 0;
	std::uint64_t sample_count = 0;
	std::uint64_t cpu_end_to_end_units = 0;
	std::uint64_t offload_units = 0;
	std::uint64_t batch_units = 0;
	std::uint64_t transfer_units = 0;
	std::uint64_t synchronization_units = 0;
};

struct PortableTuningPlan
{
	bool valid = false;
	PortableTuningDecision decision = PortableTuningDecision::reject_invalid_evidence;
	std::string workload;
	std::string adapter;
	std::uint64_t hardware_hash = 0;
	std::uint64_t stream_count = 0;
	std::uint64_t batch_size = 0;
	std::uint64_t resident_limit = 0;
	std::uint64_t cpu_end_to_end_units = 0;
	std::uint64_t selected_units = 0;
	std::uint64_t benefit_units = 0;
};

inline bool operator==(const PortableTuningEvidence& lhs, const PortableTuningEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload && lhs.adapter == rhs.adapter &&
	       lhs.program_digest == rhs.program_digest &&
	       lhs.profile_digest == rhs.profile_digest &&
	       lhs.comparison_digest == rhs.comparison_digest &&
	       lhs.result_digest == rhs.result_digest && lhs.hardware_hash == rhs.hardware_hash &&
	       lhs.sample_count == rhs.sample_count &&
	       lhs.cpu_end_to_end_units == rhs.cpu_end_to_end_units &&
	       lhs.offload_units == rhs.offload_units && lhs.batch_units == rhs.batch_units &&
	       lhs.transfer_units == rhs.transfer_units &&
	       lhs.synchronization_units == rhs.synchronization_units;
}

inline bool operator==(const PortableTuningPlan& lhs, const PortableTuningPlan& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.workload == rhs.workload && lhs.adapter == rhs.adapter &&
	       lhs.hardware_hash == rhs.hardware_hash && lhs.stream_count == rhs.stream_count &&
	       lhs.batch_size == rhs.batch_size && lhs.resident_limit == rhs.resident_limit &&
	       lhs.cpu_end_to_end_units == rhs.cpu_end_to_end_units &&
	       lhs.selected_units == rhs.selected_units && lhs.benefit_units == rhs.benefit_units;
}

inline bool portable_tuning_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kPortableTuningMaxNameLength;
}

inline bool portable_tuning_evidence_valid(const PortableTuningEvidence& evidence)
{
	return evidence.valid && portable_tuning_name_valid(evidence.workload) &&
	       portable_tuning_name_valid(evidence.adapter) && evidence.program_digest != 0 &&
	       evidence.profile_digest != 0 && evidence.comparison_digest != 0 &&
	       evidence.result_digest != 0 && evidence.hardware_hash != 0 &&
	       evidence.sample_count != 0 && evidence.sample_count <= kPortableTuningMaxSamples &&
	       evidence.cpu_end_to_end_units != 0 &&
	       evidence.cpu_end_to_end_units <= kPortableTuningMaxUnits &&
	       evidence.offload_units != 0 && evidence.offload_units <= kPortableTuningMaxUnits &&
	       evidence.batch_units != 0 && evidence.batch_units <= kPortableTuningMaxUnits &&
	       evidence.transfer_units <= kPortableTuningMaxUnits &&
	       evidence.synchronization_units <= kPortableTuningMaxUnits;
}

inline PortableTuningEvidence make_portable_tuning_evidence(
    std::string workload, std::string adapter, std::uint64_t program_digest,
    std::uint64_t profile_digest, std::uint64_t comparison_digest, std::uint64_t result_digest,
    std::uint64_t hardware_hash, std::uint64_t sample_count, std::uint64_t cpu_end_to_end_units,
    std::uint64_t offload_units, std::uint64_t batch_units, std::uint64_t transfer_units,
    std::uint64_t synchronization_units)
{
	PortableTuningEvidence evidence;
	evidence.workload = std::move(workload);
	evidence.adapter = std::move(adapter);
	evidence.program_digest = program_digest;
	evidence.profile_digest = profile_digest;
	evidence.comparison_digest = comparison_digest;
	evidence.result_digest = result_digest;
	evidence.hardware_hash = hardware_hash;
	evidence.sample_count = sample_count;
	evidence.cpu_end_to_end_units = cpu_end_to_end_units;
	evidence.offload_units = offload_units;
	evidence.batch_units = batch_units;
	evidence.transfer_units = transfer_units;
	evidence.synchronization_units = synchronization_units;
	evidence.valid = true;
	evidence.valid = portable_tuning_evidence_valid(evidence);
	return evidence;
}

inline std::uint64_t portable_tuning_selected_units(const PortableTuningEvidence& evidence)
{
	return evidence.batch_units < evidence.offload_units ? evidence.batch_units
	                                                     : evidence.offload_units;
}

inline bool portable_tuning_evidence_matches(const PortableTuningEvidence& evidence,
                                             const SpecializedAdapterEligibility& eligibility)
{
	return eligibility.workload == evidence.workload && eligibility.adapter == evidence.adapter &&
	       eligibility.sample_count == evidence.sample_count &&
	       eligibility.cpu_end_to_end_units == evidence.cpu_end_to_end_units &&
	       eligibility.specialized_end_to_end_units == portable_tuning_selected_units(evidence);
}

inline std::uint64_t portable_tuning_capped_step(std::uint64_t value, std::uint64_t maximum)
{
	return value > maximum ? maximum : value;
}

inline PortableTuningPlan portable_tuning_rejection(PortableTuningDecision decision,
                                                    const PortableTuningEvidence& evidence)
{
	PortableTuningPlan plan;
	plan.decision = decision;
	plan.workload = evidence.workload;
	plan.adapter = evidence.adapter;
	plan.hardware_hash = evidence.hardware_hash;
	plan.cpu_end_to_end_units = evidence.cpu_end_to_end_units;
	plan.selected_units = portable_tuning_selected_units(evidence);
	return plan;
}

inline PortableTuningPlan evaluate_portable_execution_tuning(
    const PortableTuningEvidence& evidence, const SpecializedAdapterEligibility& eligibility)
{
	if (!portable_tuning_evidence_valid(evidence))
	{
		return PortableTuningPlan{};
	}
	if (!portable_tuning_evidence_matches(evidence, eligibility))
	{
		return portable_tuning_rejection(PortableTuningDecision::reject_evidence_mismatch, evidence);
	}
	if (!eligibility.valid ||
	    eligibility.decision != SpecializedAdapterDecision::allow_specialized_adapter ||
	    portable_tuning_selected_units(evidence) >= evidence.cpu_end_to_end_units)
	{
		return portable_tuning_rejection(PortableTuningDecision::reject_ineligible_adapter, evidence);
	}

	const std::uint64_t selected = portable_tuning_selected_units(evidence);
	const std::uint64_t benefit = evidence.cpu_end_to_end_units - selected;
	PortableTuningPlan plan;
	plan.valid = true;
	plan.decision = PortableTuningDecision::accept_portable_plan;
	plan.workload = evidence.workload;
	plan.adapter = evidence.adapter;
	plan.hardware_hash = evidence.hardware_hash;
	plan.stream_count =
	    1u + portable_tuning_capped_step(benefit / kPortableTuningBenefitUnitsPerStream,
	                                      kPortableTuningMaxStreams - 1u);
	plan.batch_size = 1u;
	if (evidence.batch_units < evidence.offload_units)
	{
		plan.batch_size =
		    2u + portable_tuning_capped_step(benefit / kPortableTuningBenefitUnitsPerBatchLevel,
		                                     kPortableTuningMaxBatchSize - 2u);
	}
	plan.resident_limit =
	    1u + portable_tuning_capped_step(evidence.transfer_units /
	                                         kPortableTuningTransferUnitsPerResident,
	                                     kPortableTuningMaxResidentLimit - 1u);
	plan.cpu_end_to_end_units = evidence.cpu_end_to_end_units;
	plan.selected_units = selected;
	plan.benefit_units = benefit;
	return plan;
}

inline std::string_view portable_tuning_decision_name(PortableTuningDecision decision)
{
	switch (decision)
	{
	case PortableTuningDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case PortableTuningDecision::reject_evidence_mismatch:
		return "reject_evidence_mismatch";
	case PortableTuningDecision::reject_ineligible_adapter:
		return "reject_ineligible_adapter";
	case PortableTuningDecision::accept_portable_plan:
		return "accept_portable_plan";
	}
	return "unknown";
}

inline std::string portable_tuning_json_escape(std::string_view value)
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

inline std::string to_portable_execution_tuning_json(const PortableTuningPlan& plan)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (plan.valid ? "true" : "false")
	    << ",\"decision\":\"" << portable_tuning_decision_name(plan.decision)
	    << "\",\"workload\":\"" << portable_tuning_json_escape(plan.workload)
	    << "\",\"adapter\":\"" << portable_tuning_json_escape(plan.adapter)
	    << "\",\"hardware_hash\":" << plan.hardware_hash
	    << ",\"plan\":{\"stream_count\":" << plan.stream_count
	    << ",\"batch_size\":" << plan.batch_size
	    << ",\"resident_limit\":" << plan.resident_limit
	    << "},\"units\":{\"cpu\":" << plan.cpu_end_to_end_units
	    << ",\"selected\":" << plan.selected_units
	    << ",\"benefit\":" << plan.benefit_units << '}';
	return out.str();
}

}
