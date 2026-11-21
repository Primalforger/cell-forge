#pragma once

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace cellforge {

inline constexpr std::size_t kDynamicGenerationMaxNameLength = 64;
inline constexpr std::uint64_t kDynamicGenerationMinSamples = 3;
inline constexpr std::uint64_t kDynamicGenerationMaxSamples = 4096;
inline constexpr std::uint64_t kDynamicGenerationMaxUnits = 1000000000ull;
inline constexpr std::uint64_t kDynamicGenerationMaxBenefitUnits = 1000000ull;

enum class DynamicKernelGenerationDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_insufficient_samples,
	reject_missing_prerequisites,
	reject_differential_mismatch,
	reject_no_end_to_end_benefit,
	reject_below_required_benefit,
	allow_dynamic_generation_consideration,
};

struct DynamicKernelGenerationEvidence
{
	bool valid = false;
	std::string workload;
	std::string kernel;
	std::uint64_t program_digest = 0;
	std::uint64_t profile_digest = 0;
	std::uint64_t hardware_hash = 0;
	std::uint64_t sample_count = 0;
	bool fixed_kernel_available = false;
	bool ir_translation_available = false;
	bool specialization_proven = false;
	std::uint64_t fixed_kernel_units = 0;
	std::uint64_t ir_translation_units = 0;
	std::uint64_t specialized_units = 0;
	std::uint64_t dynamic_units = 0;
	std::uint64_t required_benefit_units = 0;
	std::uint64_t baseline_result_digest = 0;
	std::uint64_t generated_result_digest = 0;
};

struct DynamicKernelGenerationGate
{
	bool valid = false;
	DynamicKernelGenerationDecision decision =
	    DynamicKernelGenerationDecision::reject_invalid_evidence;
	std::string workload;
	std::string kernel;
	std::uint64_t sample_count = 0;
	std::uint64_t established_units = 0;
	std::uint64_t dynamic_units = 0;
	std::uint64_t benefit_units = 0;
	std::uint64_t required_benefit_units = 0;
};

inline bool operator==(const DynamicKernelGenerationEvidence& lhs,
                       const DynamicKernelGenerationEvidence& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload && lhs.kernel == rhs.kernel &&
	       lhs.program_digest == rhs.program_digest && lhs.profile_digest == rhs.profile_digest &&
	       lhs.hardware_hash == rhs.hardware_hash && lhs.sample_count == rhs.sample_count &&
	       lhs.fixed_kernel_available == rhs.fixed_kernel_available &&
	       lhs.ir_translation_available == rhs.ir_translation_available &&
	       lhs.specialization_proven == rhs.specialization_proven &&
	       lhs.fixed_kernel_units == rhs.fixed_kernel_units &&
	       lhs.ir_translation_units == rhs.ir_translation_units &&
	       lhs.specialized_units == rhs.specialized_units &&
	       lhs.dynamic_units == rhs.dynamic_units &&
	       lhs.required_benefit_units == rhs.required_benefit_units &&
	       lhs.baseline_result_digest == rhs.baseline_result_digest &&
	       lhs.generated_result_digest == rhs.generated_result_digest;
}

inline bool operator==(const DynamicKernelGenerationGate& lhs,
                       const DynamicKernelGenerationGate& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.workload == rhs.workload && lhs.kernel == rhs.kernel &&
	       lhs.sample_count == rhs.sample_count &&
	       lhs.established_units == rhs.established_units &&
	       lhs.dynamic_units == rhs.dynamic_units && lhs.benefit_units == rhs.benefit_units &&
	       lhs.required_benefit_units == rhs.required_benefit_units;
}

inline bool dynamic_kernel_generation_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kDynamicGenerationMaxNameLength;
}

inline bool dynamic_kernel_generation_evidence_valid(
    const DynamicKernelGenerationEvidence& evidence)
{
	return evidence.valid && dynamic_kernel_generation_name_valid(evidence.workload) &&
	       dynamic_kernel_generation_name_valid(evidence.kernel) &&
	       evidence.program_digest != 0 && evidence.profile_digest != 0 &&
	       evidence.hardware_hash != 0 && evidence.sample_count != 0 &&
	       evidence.sample_count <= kDynamicGenerationMaxSamples &&
	       evidence.fixed_kernel_units != 0 &&
	       evidence.fixed_kernel_units <= kDynamicGenerationMaxUnits &&
	       evidence.ir_translation_units != 0 &&
	       evidence.ir_translation_units <= kDynamicGenerationMaxUnits &&
	       evidence.specialized_units != 0 &&
	       evidence.specialized_units <= kDynamicGenerationMaxUnits &&
	       evidence.dynamic_units != 0 &&
	       evidence.dynamic_units <= kDynamicGenerationMaxUnits &&
	       evidence.required_benefit_units <= kDynamicGenerationMaxBenefitUnits &&
	       evidence.baseline_result_digest != 0 && evidence.generated_result_digest != 0;
}

inline DynamicKernelGenerationEvidence make_dynamic_kernel_generation_evidence(
    std::string workload, std::string kernel, std::uint64_t program_digest,
    std::uint64_t profile_digest, std::uint64_t hardware_hash, std::uint64_t sample_count,
    bool fixed_kernel_available, bool ir_translation_available, bool specialization_proven,
    std::uint64_t fixed_kernel_units, std::uint64_t ir_translation_units,
    std::uint64_t specialized_units, std::uint64_t dynamic_units,
    std::uint64_t required_benefit_units, std::uint64_t baseline_result_digest,
    std::uint64_t generated_result_digest)
{
	DynamicKernelGenerationEvidence evidence;
	evidence.workload = std::move(workload);
	evidence.kernel = std::move(kernel);
	evidence.program_digest = program_digest;
	evidence.profile_digest = profile_digest;
	evidence.hardware_hash = hardware_hash;
	evidence.sample_count = sample_count;
	evidence.fixed_kernel_available = fixed_kernel_available;
	evidence.ir_translation_available = ir_translation_available;
	evidence.specialization_proven = specialization_proven;
	evidence.fixed_kernel_units = fixed_kernel_units;
	evidence.ir_translation_units = ir_translation_units;
	evidence.specialized_units = specialized_units;
	evidence.dynamic_units = dynamic_units;
	evidence.required_benefit_units = required_benefit_units;
	evidence.baseline_result_digest = baseline_result_digest;
	evidence.generated_result_digest = generated_result_digest;
	evidence.valid = true;
	evidence.valid = dynamic_kernel_generation_evidence_valid(evidence);
	return evidence;
}

inline std::uint64_t dynamic_kernel_generation_established_units(
    const DynamicKernelGenerationEvidence& evidence)
{
	std::uint64_t established = evidence.fixed_kernel_units;
	if (evidence.ir_translation_units < established)
	{
		established = evidence.ir_translation_units;
	}
	if (evidence.specialized_units < established)
	{
		established = evidence.specialized_units;
	}
	return established;
}

inline bool dynamic_kernel_generation_differential_matches(
    const DynamicKernelGenerationEvidence& evidence)
{
	return evidence.baseline_result_digest == evidence.generated_result_digest;
}

inline DynamicKernelGenerationGate dynamic_kernel_generation_rejection(
    DynamicKernelGenerationDecision decision, const DynamicKernelGenerationEvidence& evidence)
{
	DynamicKernelGenerationGate gate;
	gate.decision = decision;
	gate.workload = evidence.workload;
	gate.kernel = evidence.kernel;
	gate.sample_count = evidence.sample_count;
	gate.established_units = dynamic_kernel_generation_established_units(evidence);
	gate.dynamic_units = evidence.dynamic_units;
	gate.required_benefit_units = evidence.required_benefit_units;
	return gate;
}

inline DynamicKernelGenerationGate evaluate_dynamic_kernel_generation(
    const DynamicKernelGenerationEvidence& evidence)
{
	if (!dynamic_kernel_generation_evidence_valid(evidence))
	{
		return DynamicKernelGenerationGate{};
	}
	if (evidence.sample_count < kDynamicGenerationMinSamples)
	{
		return dynamic_kernel_generation_rejection(
		    DynamicKernelGenerationDecision::reject_insufficient_samples, evidence);
	}
	if (!evidence.fixed_kernel_available || !evidence.ir_translation_available ||
	    !evidence.specialization_proven)
	{
		return dynamic_kernel_generation_rejection(
		    DynamicKernelGenerationDecision::reject_missing_prerequisites, evidence);
	}
	if (!dynamic_kernel_generation_differential_matches(evidence))
	{
		return dynamic_kernel_generation_rejection(
		    DynamicKernelGenerationDecision::reject_differential_mismatch, evidence);
	}
	const std::uint64_t established = dynamic_kernel_generation_established_units(evidence);
	if (evidence.dynamic_units >= established)
	{
		return dynamic_kernel_generation_rejection(
		    DynamicKernelGenerationDecision::reject_no_end_to_end_benefit, evidence);
	}
	const std::uint64_t benefit = established - evidence.dynamic_units;
	if (benefit < evidence.required_benefit_units)
	{
		return dynamic_kernel_generation_rejection(
		    DynamicKernelGenerationDecision::reject_below_required_benefit, evidence);
	}

	DynamicKernelGenerationGate gate;
	gate.valid = true;
	gate.decision = DynamicKernelGenerationDecision::allow_dynamic_generation_consideration;
	gate.workload = evidence.workload;
	gate.kernel = evidence.kernel;
	gate.sample_count = evidence.sample_count;
	gate.established_units = established;
	gate.dynamic_units = evidence.dynamic_units;
	gate.benefit_units = benefit;
	gate.required_benefit_units = evidence.required_benefit_units;
	return gate;
}

inline std::string_view dynamic_kernel_generation_decision_name(
    DynamicKernelGenerationDecision decision)
{
	switch (decision)
	{
	case DynamicKernelGenerationDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case DynamicKernelGenerationDecision::reject_insufficient_samples:
		return "reject_insufficient_samples";
	case DynamicKernelGenerationDecision::reject_missing_prerequisites:
		return "reject_missing_prerequisites";
	case DynamicKernelGenerationDecision::reject_differential_mismatch:
		return "reject_differential_mismatch";
	case DynamicKernelGenerationDecision::reject_no_end_to_end_benefit:
		return "reject_no_end_to_end_benefit";
	case DynamicKernelGenerationDecision::reject_below_required_benefit:
		return "reject_below_required_benefit";
	case DynamicKernelGenerationDecision::allow_dynamic_generation_consideration:
		return "allow_dynamic_generation_consideration";
	}
	return "unknown";
}

inline std::string dynamic_kernel_generation_json_escape(std::string_view value)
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

inline std::string to_dynamic_kernel_generation_json(const DynamicKernelGenerationGate& gate)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (gate.valid ? "true" : "false")
	    << ",\"decision\":\"" << dynamic_kernel_generation_decision_name(gate.decision)
	    << "\",\"workload\":\"" << dynamic_kernel_generation_json_escape(gate.workload)
	    << "\",\"kernel\":\"" << dynamic_kernel_generation_json_escape(gate.kernel)
	    << "\",\"evidence\":{\"sample_count\":" << gate.sample_count
	    << ",\"required_benefit_units\":" << gate.required_benefit_units
	    << "},\"units\":{\"established\":" << gate.established_units
	    << ",\"dynamic\":" << gate.dynamic_units
	    << ",\"benefit\":" << gate.benefit_units << '}';
	return out.str();
}

}
