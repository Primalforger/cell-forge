#include "../../src/accelerator/adapter/specialized_adapter_eligibility.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kEligibilityProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kEligibilityProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kEligibilityComparisonDigest = 0x94d049bb133111ebull;
constexpr std::uint64_t kEligibilityResultDigest = 0xd6e8feb86659fd93ull;
constexpr std::uint64_t kEligibilityHardwareHash = 0x5851f42d4c957f2dull;

SpecializedAdapterEvidence proven_evidence()
{
	return make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1",
	    kEligibilityProgramDigest, kEligibilityProfileDigest, kEligibilityComparisonDigest,
	    kEligibilityResultDigest, kEligibilityHardwareHash, 4u, 120u, 80u, 20u, true, true);
}

}

TEST(SpecializedAdapterEligibility, AllowsProvenEndToEndBenefit)
{
	const SpecializedAdapterEvidence evidence = proven_evidence();
	const SpecializedAdapterEligibility eligibility =
	    evaluate_specialized_adapter_eligibility(evidence);

	EXPECT_TRUE(specialized_adapter_evidence_valid(evidence));
	EXPECT_TRUE(eligibility.valid);
	EXPECT_EQ(eligibility.decision, SpecializedAdapterDecision::allow_specialized_adapter);
	EXPECT_EQ(eligibility.workload, "synthetic.data_parallel");
	EXPECT_EQ(eligibility.adapter, "specialized.data_parallel");
	EXPECT_EQ(eligibility.sample_count, 4u);
	EXPECT_EQ(eligibility.cpu_end_to_end_units, 120u);
	EXPECT_EQ(eligibility.specialized_end_to_end_units, 80u);
	EXPECT_EQ(eligibility.benefit_units, 40u);
	EXPECT_EQ(eligibility.required_benefit_units, 20u);
	EXPECT_EQ(eligibility, evaluate_specialized_adapter_eligibility(proven_evidence()));
}

TEST(SpecializedAdapterEligibility, RejectsInsufficientUnverifiedAndDisabledEvidence)
{
	SpecializedAdapterEvidence insufficient = proven_evidence();
	insufficient.sample_count = kSpecializedAdapterMinSamples - 1u;
	EXPECT_TRUE(specialized_adapter_evidence_valid(insufficient));
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(insufficient).decision,
	          SpecializedAdapterDecision::reject_insufficient_samples);

	SpecializedAdapterEvidence unverified = proven_evidence();
	unverified.result_match = false;
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(unverified).decision,
	          SpecializedAdapterDecision::reject_unverified_result);

	SpecializedAdapterEvidence disabled = proven_evidence();
	disabled.allow_specialization = false;
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(disabled).decision,
	          SpecializedAdapterDecision::reject_disabled_specialization);
}

TEST(SpecializedAdapterEligibility, RejectsEqualHigherAndBelowThresholdBenefit)
{
	SpecializedAdapterEvidence equal = proven_evidence();
	equal.specialized_end_to_end_units = equal.cpu_end_to_end_units;
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(equal).decision,
	          SpecializedAdapterDecision::reject_no_end_to_end_benefit);
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(equal).benefit_units, 0u);

	SpecializedAdapterEvidence higher = proven_evidence();
	higher.specialized_end_to_end_units = higher.cpu_end_to_end_units + 1u;
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(higher).decision,
	          SpecializedAdapterDecision::reject_no_end_to_end_benefit);

	SpecializedAdapterEvidence below_threshold = proven_evidence();
	below_threshold.required_benefit_units = 41u;
	EXPECT_EQ(evaluate_specialized_adapter_eligibility(below_threshold).decision,
	          SpecializedAdapterDecision::reject_no_end_to_end_benefit);
}

TEST(SpecializedAdapterEligibility, RejectsInvalidEvidenceAndOverflow)
{
	const SpecializedAdapterEligibility empty =
	    evaluate_specialized_adapter_eligibility(SpecializedAdapterEvidence{});
	EXPECT_FALSE(empty.valid);
	EXPECT_EQ(empty.decision, SpecializedAdapterDecision::reject_invalid_evidence);

	EXPECT_FALSE(specialized_adapter_evidence_valid(
	    make_specialized_adapter_evidence("", "specialized.data_parallel", "profile.v1",
	                                      kEligibilityProgramDigest, kEligibilityProfileDigest,
	                                      kEligibilityComparisonDigest, kEligibilityResultDigest,
	                                      kEligibilityHardwareHash, 4u, 120u, 80u, 20u, true,
	                                      true)));
	EXPECT_FALSE(specialized_adapter_evidence_valid(make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1", 0ull,
	    kEligibilityProfileDigest, kEligibilityComparisonDigest, kEligibilityResultDigest,
	    kEligibilityHardwareHash, 4u, 120u, 80u, 20u, true, true)));
	EXPECT_FALSE(specialized_adapter_evidence_valid(make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1",
	    kEligibilityProgramDigest, kEligibilityProfileDigest, kEligibilityComparisonDigest,
	    kEligibilityResultDigest, kEligibilityHardwareHash, kSpecializedAdapterMaxSamples + 1u,
	    120u, 80u, 20u, true, true)));
	EXPECT_FALSE(specialized_adapter_evidence_valid(make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1",
	    kEligibilityProgramDigest, kEligibilityProfileDigest, kEligibilityComparisonDigest,
	    kEligibilityResultDigest, kEligibilityHardwareHash, 4u, kSpecializedAdapterMaxUnits + 1u,
	    80u, 20u, true, true)));
	EXPECT_FALSE(specialized_adapter_evidence_valid(make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1",
	    kEligibilityProgramDigest, kEligibilityProfileDigest, kEligibilityComparisonDigest,
	    kEligibilityResultDigest, kEligibilityHardwareHash, 4u, 120u, 80u,
	    kSpecializedAdapterMaxBenefitUnits + 1u, true, true)));
}

TEST(SpecializedAdapterEligibility, JsonIsStableAndTimingFree)
{
	const SpecializedAdapterEligibility eligibility =
	    evaluate_specialized_adapter_eligibility(proven_evidence());
	const std::string json = to_specialized_adapter_eligibility_json(eligibility);
	EXPECT_EQ(json, to_specialized_adapter_eligibility_json(eligibility));

	const std::vector<const char*> expected = {
	    "\"decision\":\"allow_specialized_adapter\"",
	    "\"workload\":\"synthetic.data_parallel\"",
	    "\"adapter\":\"specialized.data_parallel\"",
	    "\"sample_count\":4",
	    "\"required_benefit_units\":20",
	    "\"cpu\":120",
	    "\"specialized\":80",
	    "\"benefit\":40",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const std::vector<const char*> forbidden = {"gpu",     "time",  "clock",  "chrono",
	                                             "latency", "speedup", "fps", "hz", "utilization",
	                                             "wall"};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}

	EXPECT_EQ(specialized_adapter_decision_name(SpecializedAdapterDecision::reject_invalid_evidence),
	          "reject_invalid_evidence");
	EXPECT_EQ(
	    specialized_adapter_decision_name(SpecializedAdapterDecision::reject_insufficient_samples),
	    "reject_insufficient_samples");
	EXPECT_EQ(specialized_adapter_decision_name(SpecializedAdapterDecision::reject_unverified_result),
	          "reject_unverified_result");
	EXPECT_EQ(
	    specialized_adapter_decision_name(SpecializedAdapterDecision::reject_disabled_specialization),
	    "reject_disabled_specialization");
	EXPECT_EQ(
	    specialized_adapter_decision_name(SpecializedAdapterDecision::reject_no_end_to_end_benefit),
	    "reject_no_end_to_end_benefit");
	EXPECT_EQ(
	    specialized_adapter_decision_name(SpecializedAdapterDecision::allow_specialized_adapter),
	    "allow_specialized_adapter");
}
