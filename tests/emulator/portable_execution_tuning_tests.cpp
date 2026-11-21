#include "../../src/accelerator/tuning/portable_execution_tuning.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kTuningProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kTuningProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kTuningComparisonDigest = 0x94d049bb133111ebull;
constexpr std::uint64_t kTuningResultDigest = 0xd6e8feb86659fd93ull;
constexpr std::uint64_t kTuningHardwareHash = 0x5851f42d4c957f2dull;

SpecializedAdapterEligibility proven_eligibility(std::uint64_t specialized_units = 80u)
{
	const SpecializedAdapterEvidence evidence = make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1",
	    kTuningProgramDigest, kTuningProfileDigest, kTuningComparisonDigest, kTuningResultDigest,
	    kTuningHardwareHash, 4u, 120u, specialized_units, 20u, true, true);
	return evaluate_specialized_adapter_eligibility(evidence);
}

PortableTuningEvidence tuning_evidence(std::uint64_t offload_units = 90u,
                                       std::uint64_t batch_units = 80u,
                                       std::uint64_t transfer_units = 30000u,
                                       std::uint64_t synchronization_units = 5000u,
                                       std::uint64_t cpu_end_to_end_units = 120u)
{
	return make_portable_tuning_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", kTuningProgramDigest,
	    kTuningProfileDigest, kTuningComparisonDigest, kTuningResultDigest, kTuningHardwareHash, 4u,
	    cpu_end_to_end_units, offload_units, batch_units, transfer_units, synchronization_units);
}

}

TEST(PortableExecutionTuning, AcceptsVerifiedBatchPlan)
{
	const PortableTuningEvidence evidence = tuning_evidence();
	const PortableTuningPlan plan = evaluate_portable_execution_tuning(evidence, proven_eligibility());

	EXPECT_TRUE(portable_tuning_evidence_valid(evidence));
	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan.decision, PortableTuningDecision::accept_portable_plan);
	EXPECT_EQ(plan.workload, "synthetic.data_parallel");
	EXPECT_EQ(plan.adapter, "specialized.data_parallel");
	EXPECT_EQ(plan.hardware_hash, kTuningHardwareHash);
	EXPECT_EQ(plan.stream_count, 5u);
	EXPECT_EQ(plan.batch_size, 10u);
	EXPECT_EQ(plan.resident_limit, 2u);
	EXPECT_EQ(plan.selected_units, 80u);
	EXPECT_EQ(plan.benefit_units, 40u);
	EXPECT_EQ(plan, evaluate_portable_execution_tuning(tuning_evidence(), proven_eligibility()));
}

TEST(PortableExecutionTuning, KeepsSingleWorkWhenOffloadIsLower)
{
	const PortableTuningEvidence evidence = tuning_evidence(70u, 90u, 10000u, 5000u);
	const PortableTuningPlan plan = evaluate_portable_execution_tuning(evidence, proven_eligibility(70u));

	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan.decision, PortableTuningDecision::accept_portable_plan);
	EXPECT_EQ(plan.stream_count, 6u);
	EXPECT_EQ(plan.batch_size, 1u);
	EXPECT_EQ(plan.resident_limit, 1u);
	EXPECT_EQ(plan.selected_units, 70u);
	EXPECT_EQ(plan.benefit_units, 50u);
}

TEST(PortableExecutionTuning, RejectsInvalidMismatchedAndIneligibleEvidence)
{
	const PortableTuningPlan empty =
	    evaluate_portable_execution_tuning(PortableTuningEvidence{}, proven_eligibility());
	EXPECT_FALSE(empty.valid);
	EXPECT_EQ(empty.decision, PortableTuningDecision::reject_invalid_evidence);

	const PortableTuningPlan mismatch =
	    evaluate_portable_execution_tuning(tuning_evidence(90u, 70u), proven_eligibility());
	EXPECT_EQ(mismatch.decision, PortableTuningDecision::reject_evidence_mismatch);

	const SpecializedAdapterEvidence unverified_evidence = make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1", kTuningProgramDigest,
	    kTuningProfileDigest, kTuningComparisonDigest, kTuningResultDigest, kTuningHardwareHash, 4u,
	    120u, 80u, 20u, false, true);
	const PortableTuningPlan ineligible = evaluate_portable_execution_tuning(
	    tuning_evidence(), evaluate_specialized_adapter_eligibility(unverified_evidence));
	EXPECT_EQ(ineligible.decision, PortableTuningDecision::reject_ineligible_adapter);
}

TEST(PortableExecutionTuning, ClampsBoundedPlanLevels)
{
	const PortableTuningEvidence evidence =
	    tuning_evidence(100u, 50u, kPortableTuningMaxUnits, 0u, 1000u);
	const SpecializedAdapterEvidence eligibility_evidence = make_specialized_adapter_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel", "profile.v1", kTuningProgramDigest,
	    kTuningProfileDigest, kTuningComparisonDigest, kTuningResultDigest, kTuningHardwareHash, 4u,
	    1000u, 50u, 20u, true, true);
	const SpecializedAdapterEligibility eligibility =
	    evaluate_specialized_adapter_eligibility(eligibility_evidence);
	const PortableTuningPlan plan = evaluate_portable_execution_tuning(evidence, eligibility);

	ASSERT_TRUE(plan.valid);
	EXPECT_EQ(plan.decision, PortableTuningDecision::accept_portable_plan);
	EXPECT_EQ(plan.stream_count, kPortableTuningMaxStreams);
	EXPECT_EQ(plan.batch_size, kPortableTuningMaxBatchSize);
	EXPECT_EQ(plan.resident_limit, kPortableTuningMaxResidentLimit);
	EXPECT_EQ(plan.benefit_units, 950u);
}

TEST(PortableExecutionTuning, JsonIsStableAndTimingFree)
{
	const PortableTuningPlan plan = evaluate_portable_execution_tuning(tuning_evidence(),
	                                                                  proven_eligibility());
	const std::string json = to_portable_execution_tuning_json(plan);
	EXPECT_EQ(json, to_portable_execution_tuning_json(plan));

	const std::vector<const char*> expected = {
	    "\"decision\":\"accept_portable_plan\"",
	    "\"workload\":\"synthetic.data_parallel\"",
	    "\"adapter\":\"specialized.data_parallel\"",
	    "\"stream_count\":5",
	    "\"batch_size\":10",
	    "\"resident_limit\":2",
	    "\"cpu\":120",
	    "\"selected\":80",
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

	EXPECT_EQ(portable_tuning_decision_name(PortableTuningDecision::reject_invalid_evidence),
	          "reject_invalid_evidence");
	EXPECT_EQ(portable_tuning_decision_name(PortableTuningDecision::reject_evidence_mismatch),
	          "reject_evidence_mismatch");
	EXPECT_EQ(portable_tuning_decision_name(PortableTuningDecision::reject_ineligible_adapter),
	          "reject_ineligible_adapter");
	EXPECT_EQ(portable_tuning_decision_name(PortableTuningDecision::accept_portable_plan),
	          "accept_portable_plan");
}
