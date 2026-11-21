#pragma once

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace cellforge {

inline constexpr std::size_t kProfiledSpecializationMaxNameLength = 64;
inline constexpr std::uint64_t kProfiledSpecializationMinSamples = 3;
inline constexpr std::uint64_t kProfiledSpecializationMaxSamples = 4096;
inline constexpr std::uint64_t kProfiledSpecializationMaxUnits = 1000000000ull;
inline constexpr std::uint64_t kProfiledSpecializationMaxBenefitUnits = 1000000ull;

enum class ProfiledKernelSpecializationDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_insufficient_samples,
	reject_differential_mismatch,
	reject_no_end_to_end_benefit,
	reject_below_required_benefit,
	allow_profiled_kernel_specialization,
};

struct ProfiledKernelSpecializationEvidence
{
	bool valid = false;
	std::string workload;
	std::string kernel;
	std::uint64_t program_digest = 0;
	std::uint64_t profile_digest = 0;
	std::uint64_t hardware_hash = 0;
	std::uint64_t sample_count = 0;
	std::uint64_t baseline_units = 0;
	std::uint64_t specialized_units = 0;
	std::uint64_t required_benefit_units = 0;
	std::uint64_t baseline_result_digest = 0;
	std::uint64_t specialized_result_digest = 0;
};

struct ProfiledKernelSpecialization
{
	bool valid = false;
	ProfiledKernelSpecializationDecision decision =
	    ProfiledKernelSpecializationDecision::reject_invalid_evidence;
	std::string workload;
	std::string kernel;
	std::uint64_t sample_count = 0;
	std::uint64_t baseline_units = 0;
	std::uint64_t specialized_units = 0;
	std::uint64_t benefit_units = 0;
	std::uint64_t required_benefit_units = 0;
};

inline bool operator==(const ProfiledKernelSpecializationEvidence& lhs,
                       const ProfiledKernelSpecializationEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload && lhs.kernel == rhs.kernel &&
	       lhs.program_digest == rhs.program_digest && lhs.profile_digest == rhs.profile_digest &&
	       lhs.hardware_hash == rhs.hardware_hash && lhs.sample_count == rhs.sample_count &&
	       lhs.baseline_units == rhs.baseline_units &&
	       lhs.specialized_units == rhs.specialized_units &&
	       lhs.required_benefit_units == rhs.required_benefit_units &&
	       lhs.baseline_result_digest == rhs.baseline_result_digest &&
	       lhs.specialized_result_digest == rhs.specialized_result_digest;
}

inline bool operator==(const ProfiledKernelSpecialization& lhs,
                       const ProfiledKernelSpecialization& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.workload == rhs.workload && lhs.kernel == rhs.kernel &&
	       lhs.sample_count == rhs.sample_count && lhs.baseline_units == rhs.baseline_units &&
	       lhs.specialized_units == rhs.specialized_units &&
	       lhs.benefit_units == rhs.benefit_units &&
	       lhs.required_benefit_units == rhs.required_benefit_units;
}

inline bool profiled_kernel_specialization_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kProfiledSpecializationMaxNameLength;
}

inline bool profiled_kernel_specialization_evidence_valid(
    const ProfiledKernelSpecializationEvidence& evidence)
{
	return evidence.valid && profiled_kernel_specialization_name_valid(evidence.workload) &&
	       profiled_kernel_specialization_name_valid(evidence.kernel) &&
	       evidence.program_digest != 0 && evidence.profile_digest != 0 &&
	       evidence.hardware_hash != 0 && evidence.sample_count != 0 &&
	       evidence.sample_count <= kProfiledSpecializationMaxSamples &&
	       evidence.baseline_units != 0 &&
	       evidence.baseline_units <= kProfiledSpecializationMaxUnits &&
	       evidence.specialized_units != 0 &&
	       evidence.specialized_units <= kProfiledSpecializationMaxUnits &&
	       evidence.required_benefit_units <= kProfiledSpecializationMaxBenefitUnits &&
	       evidence.baseline_result_digest != 0 && evidence.specialized_result_digest != 0;
}

inline ProfiledKernelSpecializationEvidence make_profiled_kernel_specialization_evidence(
    std::string workload, std::string kernel, std::uint64_t program_digest,
    std::uint64_t profile_digest, std::uint64_t hardware_hash, std::uint64_t sample_count,
    std::uint64_t baseline_units, std::uint64_t specialized_units,
    std::uint64_t required_benefit_units, std::uint64_t baseline_result_digest,
    std::uint64_t specialized_result_digest)
{
	ProfiledKernelSpecializationEvidence evidence;
	evidence.workload = std::move(workload);
	evidence.kernel = std::move(kernel);
	evidence.program_digest = program_digest;
	evidence.profile_digest = profile_digest;
	evidence.hardware_hash = hardware_hash;
	evidence.sample_count = sample_count;
	evidence.baseline_units = baseline_units;
	evidence.specialized_units = specialized_units;
	evidence.required_benefit_units = required_benefit_units;
	evidence.baseline_result_digest = baseline_result_digest;
	evidence.specialized_result_digest = specialized_result_digest;
	evidence.valid = true;
	evidence.valid = profiled_kernel_specialization_evidence_valid(evidence);
	return evidence;
}

inline bool profiled_kernel_specialization_differential_matches(
    const ProfiledKernelSpecializationEvidence& evidence)
{
	return evidence.baseline_result_digest == evidence.specialized_result_digest;
}

inline ProfiledKernelSpecialization profiled_kernel_specialization_rejection(
    ProfiledKernelSpecializationDecision decision,
    const ProfiledKernelSpecializationEvidence& evidence)
{
	ProfiledKernelSpecialization result;
	result.decision = decision;
	result.workload = evidence.workload;
	result.kernel = evidence.kernel;
	result.sample_count = evidence.sample_count;
	result.baseline_units = evidence.baseline_units;
	result.specialized_units = evidence.specialized_units;
	result.required_benefit_units = evidence.required_benefit_units;
	return result;
}

inline ProfiledKernelSpecialization evaluate_profiled_kernel_specialization(
    const ProfiledKernelSpecializationEvidence& evidence)
{
	if (!profiled_kernel_specialization_evidence_valid(evidence))
	{
		return ProfiledKernelSpecialization{};
	}
	if (evidence.sample_count < kProfiledSpecializationMinSamples)
	{
		return profiled_kernel_specialization_rejection(
		    ProfiledKernelSpecializationDecision::reject_insufficient_samples, evidence);
	}
	if (!profiled_kernel_specialization_differential_matches(evidence))
	{
		return profiled_kernel_specialization_rejection(
		    ProfiledKernelSpecializationDecision::reject_differential_mismatch, evidence);
	}
	if (evidence.specialized_units >= evidence.baseline_units)
	{
		return profiled_kernel_specialization_rejection(
		    ProfiledKernelSpecializationDecision::reject_no_end_to_end_benefit, evidence);
	}
	const std::uint64_t benefit = evidence.baseline_units - evidence.specialized_units;
	if (benefit < evidence.required_benefit_units)
	{
		return profiled_kernel_specialization_rejection(
		    ProfiledKernelSpecializationDecision::reject_below_required_benefit, evidence);
	}

	ProfiledKernelSpecialization result;
	result.valid = true;
	result.decision =
	    ProfiledKernelSpecializationDecision::allow_profiled_kernel_specialization;
	result.workload = evidence.workload;
	result.kernel = evidence.kernel;
	result.sample_count = evidence.sample_count;
	result.baseline_units = evidence.baseline_units;
	result.specialized_units = evidence.specialized_units;
	result.benefit_units = benefit;
	result.required_benefit_units = evidence.required_benefit_units;
	return result;
}

inline std::string_view profiled_kernel_specialization_decision_name(
    ProfiledKernelSpecializationDecision decision)
{
	switch (decision)
	{
	case ProfiledKernelSpecializationDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case ProfiledKernelSpecializationDecision::reject_insufficient_samples:
		return "reject_insufficient_samples";
	case ProfiledKernelSpecializationDecision::reject_differential_mismatch:
		return "reject_differential_mismatch";
	case ProfiledKernelSpecializationDecision::reject_no_end_to_end_benefit:
		return "reject_no_end_to_end_benefit";
	case ProfiledKernelSpecializationDecision::reject_below_required_benefit:
		return "reject_below_required_benefit";
	case ProfiledKernelSpecializationDecision::allow_profiled_kernel_specialization:
		return "allow_profiled_kernel_specialization";
	}
	return "unknown";
}

inline std::string profiled_kernel_specialization_json_escape(std::string_view value)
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

inline std::string to_profiled_kernel_specialization_json(
    const ProfiledKernelSpecialization& result)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (result.valid ? "true" : "false")
	    << ",\"decision\":\""
	    << profiled_kernel_specialization_decision_name(result.decision)
	    << "\",\"workload\":\"" << profiled_kernel_specialization_json_escape(result.workload)
	    << "\",\"kernel\":\"" << profiled_kernel_specialization_json_escape(result.kernel)
	    << "\",\"evidence\":{\"sample_count\":" << result.sample_count
	    << ",\"required_benefit_units\":" << result.required_benefit_units
	    << "},\"units\":{\"baseline\":" << result.baseline_units
	    << ",\"specialized\":" << result.specialized_units
	    << ",\"benefit\":" << result.benefit_units << '}';
	return out.str();
}

}
