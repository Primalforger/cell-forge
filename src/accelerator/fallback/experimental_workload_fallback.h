#pragma once

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace cellforge {

inline constexpr std::size_t kExperimentalFallbackMaxNameLength = 64;
inline constexpr std::uint64_t kExperimentalFallbackMaxUnits = 1000000000ull;

enum class ExperimentalWorkloadFamiliarity : std::uint8_t
{
	known,
	experimental,
	unknown,
};

enum class ExperimentalWorkloadFallbackDecision : std::uint8_t
{
	force_cpu_invalid_evidence,
	force_cpu_experimental_workload,
	force_cpu_unknown_workload,
	fallback_after_result_mismatch,
	fallback_after_ineligible_adapter,
	fallback_after_plan_mismatch,
	allow_verified_offload,
};

struct ExperimentalWorkloadFallbackEvidence
{
	bool valid = false;
	std::string workload;
	std::string adapter;
	ExperimentalWorkloadFamiliarity familiarity = ExperimentalWorkloadFamiliarity::unknown;
	bool profile_known = false;
	std::uint64_t program_digest = 0;
	std::uint64_t profile_digest = 0;
	std::uint64_t comparison_digest = 0;
	std::uint64_t result_digest = 0;
	std::uint64_t hardware_hash = 0;
	bool result_match = false;
	bool eligibility_allowed = false;
	bool plan_valid = false;
	std::string plan_workload;
	std::string plan_adapter;
	std::uint64_t plan_hardware_hash = 0;
	std::uint64_t cpu_end_to_end_units = 0;
	std::uint64_t selected_units = 0;
};

struct ExperimentalWorkloadFallback
{
	bool valid = false;
	ExperimentalWorkloadFallbackDecision decision =
	    ExperimentalWorkloadFallbackDecision::force_cpu_invalid_evidence;
	bool cpu_fallback = true;
	bool offload_allowed = false;
	std::string workload;
	std::string adapter;
	ExperimentalWorkloadFamiliarity familiarity = ExperimentalWorkloadFamiliarity::unknown;
	std::uint64_t cpu_end_to_end_units = 0;
	std::uint64_t selected_units = 0;
};

inline bool operator==(const ExperimentalWorkloadFallbackEvidence& lhs,
                       const ExperimentalWorkloadFallbackEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload && lhs.adapter == rhs.adapter &&
	       lhs.familiarity == rhs.familiarity && lhs.profile_known == rhs.profile_known &&
	       lhs.program_digest == rhs.program_digest && lhs.profile_digest == rhs.profile_digest &&
	       lhs.comparison_digest == rhs.comparison_digest &&
	       lhs.result_digest == rhs.result_digest && lhs.hardware_hash == rhs.hardware_hash &&
	       lhs.result_match == rhs.result_match &&
	       lhs.eligibility_allowed == rhs.eligibility_allowed &&
	       lhs.plan_valid == rhs.plan_valid && lhs.plan_workload == rhs.plan_workload &&
	       lhs.plan_adapter == rhs.plan_adapter &&
	       lhs.plan_hardware_hash == rhs.plan_hardware_hash &&
	       lhs.cpu_end_to_end_units == rhs.cpu_end_to_end_units &&
	       lhs.selected_units == rhs.selected_units;
}

inline bool operator==(const ExperimentalWorkloadFallback& lhs,
                       const ExperimentalWorkloadFallback& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.cpu_fallback == rhs.cpu_fallback && lhs.offload_allowed == rhs.offload_allowed &&
	       lhs.workload == rhs.workload && lhs.adapter == rhs.adapter &&
	       lhs.familiarity == rhs.familiarity &&
	       lhs.cpu_end_to_end_units == rhs.cpu_end_to_end_units &&
	       lhs.selected_units == rhs.selected_units;
}

inline bool experimental_workload_fallback_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kExperimentalFallbackMaxNameLength;
}

inline bool experimental_workload_familiarity_valid(ExperimentalWorkloadFamiliarity familiarity)
{
	switch (familiarity)
	{
	case ExperimentalWorkloadFamiliarity::known:
	case ExperimentalWorkloadFamiliarity::experimental:
	case ExperimentalWorkloadFamiliarity::unknown:
		return true;
	}
	return false;
}

inline bool experimental_workload_fallback_evidence_valid(
    const ExperimentalWorkloadFallbackEvidence& evidence)
{
	return evidence.valid && experimental_workload_fallback_name_valid(evidence.workload) &&
	       experimental_workload_fallback_name_valid(evidence.adapter) &&
	       experimental_workload_familiarity_valid(evidence.familiarity) &&
	       evidence.program_digest != 0 && evidence.profile_digest != 0 &&
	       evidence.comparison_digest != 0 && evidence.result_digest != 0 &&
	       evidence.hardware_hash != 0 && evidence.cpu_end_to_end_units != 0 &&
	       evidence.cpu_end_to_end_units <= kExperimentalFallbackMaxUnits &&
	       evidence.selected_units <= kExperimentalFallbackMaxUnits &&
	       (!evidence.plan_valid ||
	        (experimental_workload_fallback_name_valid(evidence.plan_workload) &&
	         experimental_workload_fallback_name_valid(evidence.plan_adapter) &&
	         evidence.plan_hardware_hash != 0));
}

inline ExperimentalWorkloadFallbackEvidence make_experimental_workload_fallback_evidence(
    std::string workload, std::string adapter, ExperimentalWorkloadFamiliarity familiarity,
    bool profile_known, std::uint64_t program_digest, std::uint64_t profile_digest,
    std::uint64_t comparison_digest, std::uint64_t result_digest, std::uint64_t hardware_hash,
    bool result_match, bool eligibility_allowed, bool plan_valid, std::string plan_workload,
    std::string plan_adapter, std::uint64_t plan_hardware_hash,
    std::uint64_t cpu_end_to_end_units, std::uint64_t selected_units)
{
	ExperimentalWorkloadFallbackEvidence evidence;
	evidence.workload = std::move(workload);
	evidence.adapter = std::move(adapter);
	evidence.familiarity = familiarity;
	evidence.profile_known = profile_known;
	evidence.program_digest = program_digest;
	evidence.profile_digest = profile_digest;
	evidence.comparison_digest = comparison_digest;
	evidence.result_digest = result_digest;
	evidence.hardware_hash = hardware_hash;
	evidence.result_match = result_match;
	evidence.eligibility_allowed = eligibility_allowed;
	evidence.plan_valid = plan_valid;
	evidence.plan_workload = std::move(plan_workload);
	evidence.plan_adapter = std::move(plan_adapter);
	evidence.plan_hardware_hash = plan_hardware_hash;
	evidence.cpu_end_to_end_units = cpu_end_to_end_units;
	evidence.selected_units = selected_units;
	evidence.valid = true;
	evidence.valid = experimental_workload_fallback_evidence_valid(evidence);
	return evidence;
}

inline bool experimental_workload_fallback_plan_matches(
    const ExperimentalWorkloadFallbackEvidence& evidence)
{
	return evidence.plan_valid && evidence.plan_workload == evidence.workload &&
	       evidence.plan_adapter == evidence.adapter &&
	       evidence.plan_hardware_hash == evidence.hardware_hash &&
	       evidence.selected_units < evidence.cpu_end_to_end_units;
}

inline ExperimentalWorkloadFallback experimental_workload_fallback_result(
    ExperimentalWorkloadFallbackDecision decision,
    const ExperimentalWorkloadFallbackEvidence& evidence)
{
	ExperimentalWorkloadFallback result;
	result.valid = evidence.valid;
	result.decision = decision;
	result.cpu_fallback = decision != ExperimentalWorkloadFallbackDecision::allow_verified_offload;
	result.offload_allowed = !result.cpu_fallback;
	result.workload = evidence.workload;
	result.adapter = evidence.adapter;
	result.familiarity = evidence.familiarity;
	result.cpu_end_to_end_units = evidence.cpu_end_to_end_units;
	result.selected_units = evidence.selected_units;
	return result;
}

inline ExperimentalWorkloadFallback evaluate_experimental_workload_fallback(
    const ExperimentalWorkloadFallbackEvidence& evidence)
{
	if (!experimental_workload_fallback_evidence_valid(evidence))
	{
		return ExperimentalWorkloadFallback{};
	}
	if (evidence.familiarity == ExperimentalWorkloadFamiliarity::experimental)
	{
		return experimental_workload_fallback_result(
		    ExperimentalWorkloadFallbackDecision::force_cpu_experimental_workload, evidence);
	}
	if (evidence.familiarity == ExperimentalWorkloadFamiliarity::unknown || !evidence.profile_known)
	{
		return experimental_workload_fallback_result(
		    ExperimentalWorkloadFallbackDecision::force_cpu_unknown_workload, evidence);
	}
	if (!evidence.result_match)
	{
		return experimental_workload_fallback_result(
		    ExperimentalWorkloadFallbackDecision::fallback_after_result_mismatch, evidence);
	}
	if (!evidence.eligibility_allowed)
	{
		return experimental_workload_fallback_result(
		    ExperimentalWorkloadFallbackDecision::fallback_after_ineligible_adapter, evidence);
	}
	if (!experimental_workload_fallback_plan_matches(evidence))
	{
		return experimental_workload_fallback_result(
		    ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch, evidence);
	}
	return experimental_workload_fallback_result(
	    ExperimentalWorkloadFallbackDecision::allow_verified_offload, evidence);
}

inline std::string_view experimental_workload_familiarity_name(
    ExperimentalWorkloadFamiliarity familiarity)
{
	switch (familiarity)
	{
	case ExperimentalWorkloadFamiliarity::known:
		return "known";
	case ExperimentalWorkloadFamiliarity::experimental:
		return "experimental";
	case ExperimentalWorkloadFamiliarity::unknown:
		return "unknown";
	}
	return "unknown";
}

inline std::string_view experimental_workload_fallback_decision_name(
    ExperimentalWorkloadFallbackDecision decision)
{
	switch (decision)
	{
	case ExperimentalWorkloadFallbackDecision::force_cpu_invalid_evidence:
		return "force_cpu_invalid_evidence";
	case ExperimentalWorkloadFallbackDecision::force_cpu_experimental_workload:
		return "force_cpu_experimental_workload";
	case ExperimentalWorkloadFallbackDecision::force_cpu_unknown_workload:
		return "force_cpu_unknown_workload";
	case ExperimentalWorkloadFallbackDecision::fallback_after_result_mismatch:
		return "fallback_after_result_mismatch";
	case ExperimentalWorkloadFallbackDecision::fallback_after_ineligible_adapter:
		return "fallback_after_ineligible_adapter";
	case ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch:
		return "fallback_after_plan_mismatch";
	case ExperimentalWorkloadFallbackDecision::allow_verified_offload:
		return "allow_verified_offload";
	}
	return "unknown";
}

inline std::string experimental_workload_fallback_json_escape(std::string_view value)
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

inline std::string to_experimental_workload_fallback_json(const ExperimentalWorkloadFallback& result)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (result.valid ? "true" : "false")
	    << ",\"decision\":\""
	    << experimental_workload_fallback_decision_name(result.decision)
	    << "\",\"cpu_fallback\":" << (result.cpu_fallback ? "true" : "false")
	    << ",\"offload_allowed\":" << (result.offload_allowed ? "true" : "false")
	    << ",\"workload\":\"" << experimental_workload_fallback_json_escape(result.workload)
	    << "\",\"adapter\":\"" << experimental_workload_fallback_json_escape(result.adapter)
	    << "\",\"familiarity\":\""
	    << experimental_workload_familiarity_name(result.familiarity)
	    << "\",\"units\":{\"cpu\":" << result.cpu_end_to_end_units
	    << ",\"selected\":" << result.selected_units << '}';
	return out.str();
}

}
