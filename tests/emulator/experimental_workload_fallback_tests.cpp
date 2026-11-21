#include "../../src/accelerator/fallback/experimental_workload_fallback.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kFallbackProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kFallbackProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kFallbackComparisonDigest = 0x94d049bb133111ebull;
constexpr std::uint64_t kFallbackResultDigest = 0xd6e8feb86659fd93ull;
constexpr std::uint64_t kFallbackHardwareHash = 0x5851f42d4c957f2dull;

ExperimentalWorkloadFallbackEvidence verified_evidence()
{
	return make_experimental_workload_fallback_evidence(
	    "synthetic.data_parallel", "specialized.data_parallel",
	    ExperimentalWorkloadFamiliarity::known, true, kFallbackProgramDigest,
	    kFallbackProfileDigest, kFallbackComparisonDigest, kFallbackResultDigest,
	    kFallbackHardwareHash, true, true, true, "synthetic.data_parallel",
	    "specialized.data_parallel", kFallbackHardwareHash, 120u, 80u);
}

}

TEST(ExperimentalWorkloadFallback, ForcesExperimentalWorkloadToCpu)
{
	ExperimentalWorkloadFallbackEvidence evidence = verified_evidence();
	evidence.familiarity = ExperimentalWorkloadFamiliarity::experimental;
	const ExperimentalWorkloadFallback result = evaluate_experimental_workload_fallback(evidence);

	EXPECT_TRUE(experimental_workload_fallback_evidence_valid(evidence));
	EXPECT_TRUE(result.valid);
	EXPECT_EQ(result.decision,
	          ExperimentalWorkloadFallbackDecision::force_cpu_experimental_workload);
	EXPECT_TRUE(result.cpu_fallback);
	EXPECT_FALSE(result.offload_allowed);
	EXPECT_EQ(result.familiarity, ExperimentalWorkloadFamiliarity::experimental);
	EXPECT_EQ(result, evaluate_experimental_workload_fallback(evidence));
}

TEST(ExperimentalWorkloadFallback, ForcesUnknownAndUnprofiledWorkloadToCpu)
{
	ExperimentalWorkloadFallbackEvidence unknown = verified_evidence();
	unknown.familiarity = ExperimentalWorkloadFamiliarity::unknown;
	const ExperimentalWorkloadFallback unknown_result =
	    evaluate_experimental_workload_fallback(unknown);
	EXPECT_EQ(unknown_result.decision,
	          ExperimentalWorkloadFallbackDecision::force_cpu_unknown_workload);
	EXPECT_TRUE(unknown_result.cpu_fallback);
	EXPECT_FALSE(unknown_result.offload_allowed);

	ExperimentalWorkloadFallbackEvidence unprofiled = verified_evidence();
	unprofiled.profile_known = false;
	const ExperimentalWorkloadFallback unprofiled_result =
	    evaluate_experimental_workload_fallback(unprofiled);
	EXPECT_EQ(unprofiled_result.decision,
	          ExperimentalWorkloadFallbackDecision::force_cpu_unknown_workload);
	EXPECT_TRUE(unprofiled_result.cpu_fallback);
	EXPECT_FALSE(unprofiled_result.offload_allowed);
}

TEST(ExperimentalWorkloadFallback, FallsBackAfterResultMismatchAndIneligibleAdapter)
{
	ExperimentalWorkloadFallbackEvidence mismatch = verified_evidence();
	mismatch.result_match = false;
	const ExperimentalWorkloadFallback mismatch_result =
	    evaluate_experimental_workload_fallback(mismatch);
	EXPECT_EQ(mismatch_result.decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_result_mismatch);
	EXPECT_TRUE(mismatch_result.cpu_fallback);
	EXPECT_FALSE(mismatch_result.offload_allowed);

	ExperimentalWorkloadFallbackEvidence ineligible = verified_evidence();
	ineligible.eligibility_allowed = false;
	const ExperimentalWorkloadFallback ineligible_result =
	    evaluate_experimental_workload_fallback(ineligible);
	EXPECT_EQ(ineligible_result.decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_ineligible_adapter);
	EXPECT_TRUE(ineligible_result.cpu_fallback);
	EXPECT_FALSE(ineligible_result.offload_allowed);
}

TEST(ExperimentalWorkloadFallback, FallsBackAfterAnyPlanMismatch)
{
	const ExperimentalWorkloadFallbackEvidence base = verified_evidence();
	ASSERT_TRUE(experimental_workload_fallback_plan_matches(base));

	ExperimentalWorkloadFallbackEvidence missing_plan = base;
	missing_plan.plan_valid = false;
	EXPECT_FALSE(experimental_workload_fallback_plan_matches(missing_plan));
	EXPECT_EQ(evaluate_experimental_workload_fallback(missing_plan).decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch);

	ExperimentalWorkloadFallbackEvidence wrong_workload = base;
	wrong_workload.plan_workload = "other.workload";
	EXPECT_FALSE(experimental_workload_fallback_plan_matches(wrong_workload));
	EXPECT_EQ(evaluate_experimental_workload_fallback(wrong_workload).decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch);

	ExperimentalWorkloadFallbackEvidence wrong_adapter = base;
	wrong_adapter.plan_adapter = "other.adapter";
	EXPECT_FALSE(experimental_workload_fallback_plan_matches(wrong_adapter));
	EXPECT_EQ(evaluate_experimental_workload_fallback(wrong_adapter).decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch);

	ExperimentalWorkloadFallbackEvidence wrong_hardware = base;
	wrong_hardware.plan_hardware_hash = 0xdeadbeefcafeull;
	EXPECT_FALSE(experimental_workload_fallback_plan_matches(wrong_hardware));
	EXPECT_EQ(evaluate_experimental_workload_fallback(wrong_hardware).decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch);

	ExperimentalWorkloadFallbackEvidence no_benefit = base;
	no_benefit.selected_units = no_benefit.cpu_end_to_end_units;
	EXPECT_FALSE(experimental_workload_fallback_plan_matches(no_benefit));
	EXPECT_EQ(evaluate_experimental_workload_fallback(no_benefit).decision,
	          ExperimentalWorkloadFallbackDecision::fallback_after_plan_mismatch);
}

TEST(ExperimentalWorkloadFallback, AllowsOnlyFullyVerifiedKnownWorkloadAndJsonIsStable)
{
	const ExperimentalWorkloadFallbackEvidence evidence = verified_evidence();
	const ExperimentalWorkloadFallback result = evaluate_experimental_workload_fallback(evidence);

	EXPECT_TRUE(result.valid);
	EXPECT_EQ(result.decision, ExperimentalWorkloadFallbackDecision::allow_verified_offload);
	EXPECT_FALSE(result.cpu_fallback);
	EXPECT_TRUE(result.offload_allowed);
	EXPECT_EQ(result.workload, "synthetic.data_parallel");
	EXPECT_EQ(result.adapter, "specialized.data_parallel");
	EXPECT_EQ(result.cpu_end_to_end_units, 120u);
	EXPECT_EQ(result.selected_units, 80u);

	const std::string json = to_experimental_workload_fallback_json(result);
	EXPECT_EQ(json, to_experimental_workload_fallback_json(result));

	const std::vector<const char*> expected = {
	    "\"valid\":true",
	    "\"decision\":\"allow_verified_offload\"",
	    "\"cpu_fallback\":false",
	    "\"offload_allowed\":true",
	    "\"workload\":\"synthetic.data_parallel\"",
	    "\"adapter\":\"specialized.data_parallel\"",
	    "\"familiarity\":\"known\"",
	    "\"cpu\":120",
	    "\"selected\":80",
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

	EXPECT_EQ(experimental_workload_fallback_decision_name(
	              ExperimentalWorkloadFallbackDecision::force_cpu_invalid_evidence),
	          "force_cpu_invalid_evidence");
	EXPECT_EQ(experimental_workload_familiarity_name(ExperimentalWorkloadFamiliarity::experimental),
	          "experimental");
	EXPECT_EQ(experimental_workload_familiarity_name(ExperimentalWorkloadFamiliarity::unknown),
	          "unknown");
}
