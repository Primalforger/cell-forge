#include "../../src/accelerator/generation/dynamic_kernel_generation_gate.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kGenerationProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kGenerationProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kGenerationHardwareHash = 0x5851f42d4c957f2dull;
constexpr std::uint64_t kGenerationResultDigest = 0xd6e8feb86659fd93ull;

DynamicKernelGenerationEvidence generation_evidence(
    std::uint64_t dynamic_units = 50u, std::uint64_t required_benefit_units = 20u,
    std::uint64_t sample_count = 4u, bool fixed_kernel_available = true,
    bool ir_translation_available = true, bool specialization_proven = true,
    std::uint64_t generated_result_digest = kGenerationResultDigest)
{
	return make_dynamic_kernel_generation_evidence(
	    "synthetic.data_parallel", "vec.mul.add.generated", kGenerationProgramDigest,
	    kGenerationProfileDigest, kGenerationHardwareHash, sample_count, fixed_kernel_available,
	    ir_translation_available, specialization_proven, 90u, 80u, 70u, dynamic_units,
	    required_benefit_units, kGenerationResultDigest, generated_result_digest);
}

}

TEST(DynamicKernelGenerationGate, AllowsJustifiedDynamicGeneration)
{
	const DynamicKernelGenerationEvidence evidence = generation_evidence();
	const DynamicKernelGenerationGate gate = evaluate_dynamic_kernel_generation(evidence);

	EXPECT_TRUE(dynamic_kernel_generation_evidence_valid(evidence));
	EXPECT_EQ(dynamic_kernel_generation_established_units(evidence), 70u);
	EXPECT_TRUE(dynamic_kernel_generation_differential_matches(evidence));
	EXPECT_TRUE(gate.valid);
	EXPECT_EQ(gate.decision,
	          DynamicKernelGenerationDecision::allow_dynamic_generation_consideration);
	EXPECT_EQ(gate.workload, "synthetic.data_parallel");
	EXPECT_EQ(gate.kernel, "vec.mul.add.generated");
	EXPECT_EQ(gate.sample_count, 4u);
	EXPECT_EQ(gate.established_units, 70u);
	EXPECT_EQ(gate.dynamic_units, 50u);
	EXPECT_EQ(gate.benefit_units, 20u);
	EXPECT_EQ(gate.required_benefit_units, 20u);
	EXPECT_EQ(gate, evaluate_dynamic_kernel_generation(generation_evidence()));
}

TEST(DynamicKernelGenerationGate, RejectsInvalidEvidenceAndInsufficientSamples)
{
	const DynamicKernelGenerationGate invalid =
	    evaluate_dynamic_kernel_generation(DynamicKernelGenerationEvidence{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.decision, DynamicKernelGenerationDecision::reject_invalid_evidence);

	const DynamicKernelGenerationGate insufficient =
	    evaluate_dynamic_kernel_generation(generation_evidence(50u, 20u, 2u));
	EXPECT_FALSE(insufficient.valid);
	EXPECT_EQ(insufficient.decision,
	          DynamicKernelGenerationDecision::reject_insufficient_samples);
}

TEST(DynamicKernelGenerationGate, RejectsMissingPrerequisites)
{
	const DynamicKernelGenerationGate no_fixed =
	    evaluate_dynamic_kernel_generation(generation_evidence(50u, 20u, 4u, false));
	EXPECT_EQ(no_fixed.decision,
	          DynamicKernelGenerationDecision::reject_missing_prerequisites);

	const DynamicKernelGenerationGate no_ir = evaluate_dynamic_kernel_generation(
	    generation_evidence(50u, 20u, 4u, true, false));
	EXPECT_EQ(no_ir.decision, DynamicKernelGenerationDecision::reject_missing_prerequisites);

	const DynamicKernelGenerationGate no_specialization = evaluate_dynamic_kernel_generation(
	    generation_evidence(50u, 20u, 4u, true, true, false));
	EXPECT_EQ(no_specialization.decision,
	          DynamicKernelGenerationDecision::reject_missing_prerequisites);
}

TEST(DynamicKernelGenerationGate, RejectsMismatchNoBenefitAndBelowThreshold)
{
	const DynamicKernelGenerationGate mismatch = evaluate_dynamic_kernel_generation(
	    generation_evidence(50u, 20u, 4u, true, true, true, 0xdeadbeefcafeull));
	EXPECT_FALSE(dynamic_kernel_generation_differential_matches(
	    generation_evidence(50u, 20u, 4u, true, true, true, 0xdeadbeefcafeull)));
	EXPECT_EQ(mismatch.decision,
	          DynamicKernelGenerationDecision::reject_differential_mismatch);

	const DynamicKernelGenerationGate no_benefit =
	    evaluate_dynamic_kernel_generation(generation_evidence(70u));
	EXPECT_EQ(no_benefit.decision,
	          DynamicKernelGenerationDecision::reject_no_end_to_end_benefit);

	const DynamicKernelGenerationGate below_threshold =
	    evaluate_dynamic_kernel_generation(generation_evidence(60u));
	EXPECT_EQ(below_threshold.decision,
	          DynamicKernelGenerationDecision::reject_below_required_benefit);
}

TEST(DynamicKernelGenerationGate, JsonIsStableAndTimingFree)
{
	const DynamicKernelGenerationGate gate = evaluate_dynamic_kernel_generation(generation_evidence());
	const std::string json = to_dynamic_kernel_generation_json(gate);
	EXPECT_EQ(json, to_dynamic_kernel_generation_json(gate));

	const std::vector<const char*> expected = {
	    "\"valid\":true",
	    "\"decision\":\"allow_dynamic_generation_consideration\"",
	    "\"workload\":\"synthetic.data_parallel\"",
	    "\"kernel\":\"vec.mul.add.generated\"",
	    "\"sample_count\":4",
	    "\"required_benefit_units\":20",
	    "\"established\":70",
	    "\"dynamic\":50",
	    "\"benefit\":20",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const std::vector<const char*> forbidden = {"gpu",     "time",  "clock",  "chrono",
	                                             "latency", "speedup", "fps", "hz",
	                                             "utilization", "wall"};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}

	EXPECT_EQ(dynamic_kernel_generation_decision_name(
	              DynamicKernelGenerationDecision::reject_missing_prerequisites),
	          "reject_missing_prerequisites");
	EXPECT_EQ(dynamic_kernel_generation_decision_name(
	              DynamicKernelGenerationDecision::reject_differential_mismatch),
	          "reject_differential_mismatch");
	EXPECT_EQ(dynamic_kernel_generation_decision_name(
	              DynamicKernelGenerationDecision::reject_below_required_benefit),
	          "reject_below_required_benefit");
}
