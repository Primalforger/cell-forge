#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace cellforge {

inline constexpr std::size_t kSpecializedAdapterMaxNameLength = 64;
inline constexpr std::uint64_t kSpecializedAdapterMinSamples = 2;
inline constexpr std::uint64_t kSpecializedAdapterMaxSamples = 4096;
inline constexpr std::uint64_t kSpecializedAdapterMaxUnits = 1000000000ull;
inline constexpr std::uint64_t kSpecializedAdapterMaxBenefitUnits = 1000000ull;

enum class SpecializedAdapterDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_insufficient_samples,
	reject_unverified_result,
	reject_disabled_specialization,
	reject_no_end_to_end_benefit,
	allow_specialized_adapter,
};

struct SpecializedAdapterEvidence
{
	bool valid = false;
	std::string workload;
	std::string adapter;
	std::string profile_name;
	std::uint64_t program_digest = 0;
	std::uint64_t profile_digest = 0;
	std::uint64_t comparison_digest = 0;
	std::uint64_t result_digest = 0;
	std::uint64_t hardware_hash = 0;
	std::uint64_t sample_count = 0;
	std::uint64_t cpu_end_to_end_units = 0;
	std::uint64_t specialized_end_to_end_units = 0;
	std::uint64_t required_benefit_units = 0;
	bool result_match = false;
	bool allow_specialization = true;
};

struct SpecializedAdapterEligibility
{
	bool valid = false;
	SpecializedAdapterDecision decision = SpecializedAdapterDecision::reject_invalid_evidence;
	std::string workload;
	std::string adapter;
	std::uint64_t sample_count = 0;
	std::uint64_t cpu_end_to_end_units = 0;
	std::uint64_t specialized_end_to_end_units = 0;
	std::uint64_t benefit_units = 0;
	std::uint64_t required_benefit_units = 0;
};

inline bool operator==(const SpecializedAdapterEvidence& lhs, const SpecializedAdapterEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload && lhs.adapter == rhs.adapter &&
	       lhs.profile_name == rhs.profile_name && lhs.program_digest == rhs.program_digest &&
	       lhs.profile_digest == rhs.profile_digest &&
	       lhs.comparison_digest == rhs.comparison_digest &&
	       lhs.result_digest == rhs.result_digest && lhs.hardware_hash == rhs.hardware_hash &&
	       lhs.sample_count == rhs.sample_count &&
	       lhs.cpu_end_to_end_units == rhs.cpu_end_to_end_units &&
	       lhs.specialized_end_to_end_units == rhs.specialized_end_to_end_units &&
	       lhs.required_benefit_units == rhs.required_benefit_units &&
	       lhs.result_match == rhs.result_match &&
	       lhs.allow_specialization == rhs.allow_specialization;
}

inline bool operator==(const SpecializedAdapterEligibility& lhs,
                       const SpecializedAdapterEligibility& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.workload == rhs.workload && lhs.adapter == rhs.adapter &&
	       lhs.sample_count == rhs.sample_count &&
	       lhs.cpu_end_to_end_units == rhs.cpu_end_to_end_units &&
	       lhs.specialized_end_to_end_units == rhs.specialized_end_to_end_units &&
	       lhs.benefit_units == rhs.benefit_units &&
	       lhs.required_benefit_units == rhs.required_benefit_units;
}

inline bool specialized_adapter_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kSpecializedAdapterMaxNameLength;
}

inline bool specialized_adapter_evidence_valid(const SpecializedAdapterEvidence& evidence)
{
	return evidence.valid && specialized_adapter_name_valid(evidence.workload) &&
	       specialized_adapter_name_valid(evidence.adapter) &&
	       specialized_adapter_name_valid(evidence.profile_name) &&
	       evidence.program_digest != 0 && evidence.profile_digest != 0 &&
	       evidence.comparison_digest != 0 && evidence.result_digest != 0 &&
	       evidence.hardware_hash != 0 && evidence.sample_count != 0 &&
	       evidence.sample_count <= kSpecializedAdapterMaxSamples &&
	       evidence.cpu_end_to_end_units != 0 &&
	       evidence.cpu_end_to_end_units <= kSpecializedAdapterMaxUnits &&
	       evidence.specialized_end_to_end_units != 0 &&
	       evidence.specialized_end_to_end_units <= kSpecializedAdapterMaxUnits &&
	       evidence.required_benefit_units <= kSpecializedAdapterMaxBenefitUnits;
}

inline SpecializedAdapterEvidence make_specialized_adapter_evidence(
    std::string workload, std::string adapter, std::string profile_name,
    std::uint64_t program_digest, std::uint64_t profile_digest,
    std::uint64_t comparison_digest, std::uint64_t result_digest, std::uint64_t hardware_hash,
    std::uint64_t sample_count, std::uint64_t cpu_end_to_end_units,
    std::uint64_t specialized_end_to_end_units, std::uint64_t required_benefit_units,
    bool result_match, bool allow_specialization)
{
	SpecializedAdapterEvidence evidence;
	evidence.workload = std::move(workload);
	evidence.adapter = std::move(adapter);
	evidence.profile_name = std::move(profile_name);
	evidence.program_digest = program_digest;
	evidence.profile_digest = profile_digest;
	evidence.comparison_digest = comparison_digest;
	evidence.result_digest = result_digest;
	evidence.hardware_hash = hardware_hash;
	evidence.sample_count = sample_count;
	evidence.cpu_end_to_end_units = cpu_end_to_end_units;
	evidence.specialized_end_to_end_units = specialized_end_to_end_units;
	evidence.required_benefit_units = required_benefit_units;
	evidence.result_match = result_match;
	evidence.allow_specialization = allow_specialization;
	evidence.valid = true;
	evidence.valid = specialized_adapter_evidence_valid(evidence);
	return evidence;
}

inline SpecializedAdapterEligibility specialized_adapter_rejection(
    SpecializedAdapterDecision decision, const SpecializedAdapterEvidence& evidence)
{
	SpecializedAdapterEligibility eligibility;
	eligibility.decision = decision;
	eligibility.workload = evidence.workload;
	eligibility.adapter = evidence.adapter;
	eligibility.sample_count = evidence.sample_count;
	eligibility.cpu_end_to_end_units = evidence.cpu_end_to_end_units;
	eligibility.specialized_end_to_end_units = evidence.specialized_end_to_end_units;
	eligibility.required_benefit_units = evidence.required_benefit_units;
	return eligibility;
}

inline SpecializedAdapterEligibility evaluate_specialized_adapter_eligibility(
    const SpecializedAdapterEvidence& evidence)
{
	if (!specialized_adapter_evidence_valid(evidence))
	{
		return SpecializedAdapterEligibility{};
	}
	if (!evidence.allow_specialization)
	{
		return specialized_adapter_rejection(
		    SpecializedAdapterDecision::reject_disabled_specialization, evidence);
	}
	if (evidence.sample_count < kSpecializedAdapterMinSamples)
	{
		return specialized_adapter_rejection(
		    SpecializedAdapterDecision::reject_insufficient_samples, evidence);
	}
	if (!evidence.result_match)
	{
		return specialized_adapter_rejection(
		    SpecializedAdapterDecision::reject_unverified_result, evidence);
	}
	if (evidence.specialized_end_to_end_units >= evidence.cpu_end_to_end_units)
	{
		return specialized_adapter_rejection(
		    SpecializedAdapterDecision::reject_no_end_to_end_benefit, evidence);
	}
	const std::uint64_t benefit =
	    evidence.cpu_end_to_end_units - evidence.specialized_end_to_end_units;
	if (benefit < evidence.required_benefit_units)
	{
		return specialized_adapter_rejection(
		    SpecializedAdapterDecision::reject_no_end_to_end_benefit, evidence);
	}

	SpecializedAdapterEligibility eligibility;
	eligibility.valid = true;
	eligibility.decision = SpecializedAdapterDecision::allow_specialized_adapter;
	eligibility.workload = evidence.workload;
	eligibility.adapter = evidence.adapter;
	eligibility.sample_count = evidence.sample_count;
	eligibility.cpu_end_to_end_units = evidence.cpu_end_to_end_units;
	eligibility.specialized_end_to_end_units = evidence.specialized_end_to_end_units;
	eligibility.benefit_units = benefit;
	eligibility.required_benefit_units = evidence.required_benefit_units;
	return eligibility;
}

inline std::string_view specialized_adapter_decision_name(SpecializedAdapterDecision decision)
{
	switch (decision)
	{
	case SpecializedAdapterDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case SpecializedAdapterDecision::reject_insufficient_samples:
		return "reject_insufficient_samples";
	case SpecializedAdapterDecision::reject_unverified_result:
		return "reject_unverified_result";
	case SpecializedAdapterDecision::reject_disabled_specialization:
		return "reject_disabled_specialization";
	case SpecializedAdapterDecision::reject_no_end_to_end_benefit:
		return "reject_no_end_to_end_benefit";
	case SpecializedAdapterDecision::allow_specialized_adapter:
		return "allow_specialized_adapter";
	}
	return "unknown";
}

inline std::string specialized_adapter_json_escape(std::string_view value)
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

inline std::string to_specialized_adapter_eligibility_json(
    const SpecializedAdapterEligibility& eligibility)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (eligibility.valid ? "true" : "false")
	    << ",\"decision\":\"" << specialized_adapter_decision_name(eligibility.decision)
	    << "\",\"workload\":\"" << specialized_adapter_json_escape(eligibility.workload)
	    << "\",\"adapter\":\"" << specialized_adapter_json_escape(eligibility.adapter)
	    << "\",\"evidence\":{\"sample_count\":" << eligibility.sample_count
	    << ",\"required_benefit_units\":" << eligibility.required_benefit_units
	    << "},\"units\":{\"cpu\":" << eligibility.cpu_end_to_end_units
	    << ",\"specialized\":" << eligibility.specialized_end_to_end_units
	    << ",\"benefit\":" << eligibility.benefit_units << '}';
	return out.str();
}

}
