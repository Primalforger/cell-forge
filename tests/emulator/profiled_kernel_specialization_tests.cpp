#include "../../src/accelerator/specialization/profiled_kernel_specialization.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kSpecializationProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kSpecializationProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kSpecializationHardwareHash = 0x5851f42d4c957f2dull;
constexpr std::uint64_t kSpecializationResultDigest = 0xd6e8feb86659fd93ull;

ProfiledKernelSpecializationEvidence profiled_evidence(
    std::uint64_t baseline_units = 120u, std::uint64_t specialized_units = 80u,
    std::uint64_t required_benefit_units = 20u, std::uint64_t sample_count = 4u,
    std::uint64_t specialized_result_digest = kSpecializationResultDigest)
{
	return make_profiled_kernel_specialization_evidence(
	    "synthetic.data_parallel", "vec.mul.add.f32", kSpecializationProgramDigest,
	    kSpecializationProfileDigest, kSpecializationHardwareHash, sample_count, baseline_units,
	    specialized_units, required_benefit_units, kSpecializationResultDigest,
	    specialized_result_digest);
}

}

TEST(ProfiledKernelSpecialization, AllowsVerifiedEndToEndBenefit)
{
	const ProfiledKernelSpecializationEvidence evidence = profiled_evidence();
	const ProfiledKernelSpecialization result = evaluate_profiled_kernel_specialization(evidence);

	EXPECT_TRUE(profiled_kernel_specialization_evidence_valid(evidence));
	EXPECT_TRUE(profiled_kernel_specialization_differential_matches(evidence));
	EXPECT_TRUE(result.valid);
	EXPECT_EQ(result.decision,
	          ProfiledKernelSpecializationDecision::allow_profiled_kernel_specialization);
	EXPECT_EQ(result.workload, "synthetic.data_parallel");
	EXPECT_EQ(result.kernel, "vec.mul.add.f32");
	EXPECT_EQ(result.sample_count, 4u);
	EXPECT_EQ(result.baseline_units, 120u);
	EXPECT_EQ(result.specialized_units, 80u);
	EXPECT_EQ(result.benefit_units, 40u);
	EXPECT_EQ(result.required_benefit_units, 20u);
	EXPECT_EQ(result, evaluate_profiled_kernel_specialization(profiled_evidence()));
}

TEST(ProfiledKernelSpecialization, RejectsInvalidEvidenceAndInsufficientSamples)
{
	const ProfiledKernelSpecialization invalid =
	    evaluate_profiled_kernel_specialization(ProfiledKernelSpecializationEvidence{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.decision,
	          ProfiledKernelSpecializationDecision::reject_invalid_evidence);

	const ProfiledKernelSpecialization insufficient =
	    evaluate_profiled_kernel_specialization(profiled_evidence(120u, 80u, 20u, 2u));
	EXPECT_FALSE(insufficient.valid);
	EXPECT_EQ(insufficient.decision,
	          ProfiledKernelSpecializationDecision::reject_insufficient_samples);
}

TEST(ProfiledKernelSpecialization, RejectsDifferentialMismatch)
{
	const ProfiledKernelSpecializationEvidence evidence =
	    profiled_evidence(120u, 80u, 20u, 4u, 0xdeadbeefcafeull);
	const ProfiledKernelSpecialization result = evaluate_profiled_kernel_specialization(evidence);

	EXPECT_TRUE(profiled_kernel_specialization_evidence_valid(evidence));
	EXPECT_FALSE(profiled_kernel_specialization_differential_matches(evidence));
	EXPECT_FALSE(result.valid);
	EXPECT_EQ(result.decision,
	          ProfiledKernelSpecializationDecision::reject_differential_mismatch);
}

TEST(ProfiledKernelSpecialization, RejectsNoBenefitAndBelowRequiredBenefit)
{
	const ProfiledKernelSpecialization no_benefit =
	    evaluate_profiled_kernel_specialization(profiled_evidence(120u, 120u, 20u));
	EXPECT_FALSE(no_benefit.valid);
	EXPECT_EQ(no_benefit.decision,
	          ProfiledKernelSpecializationDecision::reject_no_end_to_end_benefit);

	const ProfiledKernelSpecialization below_threshold =
	    evaluate_profiled_kernel_specialization(profiled_evidence(120u, 110u, 20u));
	EXPECT_FALSE(below_threshold.valid);
	EXPECT_EQ(below_threshold.decision,
	          ProfiledKernelSpecializationDecision::reject_below_required_benefit);
}

TEST(ProfiledKernelSpecialization, JsonIsStableAndTimingFree)
{
	const ProfiledKernelSpecialization result =
	    evaluate_profiled_kernel_specialization(profiled_evidence());
	const std::string json = to_profiled_kernel_specialization_json(result);
	EXPECT_EQ(json, to_profiled_kernel_specialization_json(result));

	const std::vector<const char*> expected = {
	    "\"valid\":true",
	    "\"decision\":\"allow_profiled_kernel_specialization\"",
	    "\"workload\":\"synthetic.data_parallel\"",
	    "\"kernel\":\"vec.mul.add.f32\"",
	    "\"sample_count\":4",
	    "\"required_benefit_units\":20",
	    "\"baseline\":120",
	    "\"specialized\":80",
	    "\"benefit\":40",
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

	EXPECT_EQ(profiled_kernel_specialization_decision_name(
	              ProfiledKernelSpecializationDecision::reject_differential_mismatch),
	          "reject_differential_mismatch");
	EXPECT_EQ(profiled_kernel_specialization_decision_name(
	              ProfiledKernelSpecializationDecision::reject_no_end_to_end_benefit),
	          "reject_no_end_to_end_benefit");
	EXPECT_EQ(profiled_kernel_specialization_decision_name(
	              ProfiledKernelSpecializationDecision::reject_below_required_benefit),
	          "reject_below_required_benefit");
}
