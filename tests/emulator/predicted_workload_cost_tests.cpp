#include "../../src/accelerator/cost/predicted_workload_cost.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

using namespace cellforge;

namespace {

WorkloadProfile data_profile(std::uint64_t input_bytes = 400u,
                             std::uint64_t output_bytes = 200u)
{
	return make_workload_profile("synthetic.data_parallel", 0x9e3779b97f4a7c15ull, 100u, 20u, 60u,
	                             2u, 10u, 5u, 1u, 2u, 64u, input_bytes, output_bytes, 256u, 8u);
}

WorkloadProfile short_profile()
{
	return make_workload_profile("synthetic.short", 0x85ebca6b0a1b2c3dull, 16u, 10u, 4u, 0u, 0u, 0u,
	                             0u, 2u, 64u, 64u, 32u, 256u, 8u);
}

WorkloadClassification classify_profile(const WorkloadProfile& profile,
                                        std::uint64_t similar_workload_count)
{
	return classify_workload(make_workload_classification_context(profile, similar_workload_count));
}

}

TEST(PredictedWorkloadCost, BuildsCpuAndOffloadAccountsFromProfile)
{
	const WorkloadProfile profile = data_profile();
	const WorkloadClassification classification = classify_profile(profile, 1u);
	const WorkloadCostEstimate estimate = estimate_workload_cost(profile, classification);
	EXPECT_TRUE(workload_profile_valid(profile));
	EXPECT_TRUE(workload_classification_valid(classification));
	EXPECT_TRUE(estimate.valid);
	EXPECT_EQ(estimate.decision, WorkloadCostDecision::allow_offload);
	EXPECT_EQ(estimate.cpu_decode_units, 100u);
	EXPECT_EQ(estimate.cpu_execute_units, 455u);
	EXPECT_EQ(estimate.cpu_memory_units, 4u);
	EXPECT_EQ(estimate.cpu_total_units, 559u);
	EXPECT_EQ(estimate.offload_submission_units, 32u);
	EXPECT_EQ(estimate.offload_transfer_units, 11u);
	EXPECT_EQ(estimate.offload_kernel_units, 103u);
	EXPECT_EQ(estimate.offload_synchronization_units, 4u);
	EXPECT_EQ(estimate.offload_total_units, 150u);
	EXPECT_EQ(estimate.benefit_units, 409u);
}

TEST(PredictedWorkloadCost, RejectsClassifierCpuWorkloadsEvenWhenPredictedOffloadIsLower)
{
	const WorkloadProfile profile = short_profile();
	const WorkloadClassification classification = classify_profile(profile, 8u);
	const WorkloadCostEstimate estimate = estimate_workload_cost(profile, classification);
	EXPECT_EQ(classification.backend, WorkloadBackendAdvice::prefer_cpu);
	EXPECT_TRUE(estimate.valid);
	EXPECT_EQ(estimate.decision, WorkloadCostDecision::reject_classifier_cpu);
	EXPECT_LT(estimate.offload_total_units, estimate.cpu_total_units);
	EXPECT_EQ(estimate.benefit_units, 0u);
}

TEST(PredictedWorkloadCost, HonorsBatchAdviceAndSimilarWorkloadAmortization)
{
	const WorkloadProfile profile = data_profile();
	const WorkloadCostEstimate single =
	    estimate_workload_cost(profile, classify_profile(profile, 1u));
	const WorkloadCostEstimate batch =
	    estimate_workload_cost(profile, classify_profile(profile, 4u));
	EXPECT_EQ(single.backend, WorkloadBackendAdvice::prefer_cuda);
	EXPECT_EQ(batch.backend, WorkloadBackendAdvice::prefer_cuda_batch);
	EXPECT_EQ(single.decision, WorkloadCostDecision::allow_offload);
	EXPECT_EQ(batch.decision, WorkloadCostDecision::allow_offload);
	EXPECT_EQ(single.offload_submission_units, 32u);
	EXPECT_EQ(batch.offload_submission_units, 8u);
	EXPECT_GT(batch.benefit_units, single.benefit_units);
}

TEST(PredictedWorkloadCost, RejectsNoBenefitWhenPredictedOffloadCostIsHigher)
{
	const WorkloadProfile profile = data_profile(1000000u, 1000000u);
	const WorkloadClassification classification = classify_profile(profile, 1u);
	const WorkloadCostEstimate estimate = estimate_workload_cost(profile, classification);
	EXPECT_EQ(classification.category, WorkloadCategory::data_parallel);
	EXPECT_TRUE(estimate.valid);
	EXPECT_EQ(estimate.decision, WorkloadCostDecision::reject_no_benefit);
	EXPECT_GT(estimate.offload_total_units, estimate.cpu_total_units);
	EXPECT_EQ(estimate.benefit_units, 0u);
}

TEST(PredictedWorkloadCost, RejectsInvalidInputsAndEmitsStableTimingFreeJson)
{
	const WorkloadProfile profile = data_profile();
	const WorkloadClassification classification = classify_profile(profile, 1u);
	const WorkloadCostEstimate invalid_profile =
	    estimate_workload_cost(WorkloadProfile{}, classification);
	const WorkloadCostEstimate invalid_classification =
	    estimate_workload_cost(profile, classify_profile(short_profile(), 1u));
	EXPECT_FALSE(invalid_profile.valid);
	EXPECT_EQ(invalid_profile.decision, WorkloadCostDecision::reject_invalid_profile);
	EXPECT_FALSE(invalid_classification.valid);
	EXPECT_EQ(invalid_classification.decision, WorkloadCostDecision::reject_invalid_classification);

	const WorkloadCostEstimate estimate = estimate_workload_cost(profile, classification);
	const std::string json = to_workload_cost_estimate_json(estimate);
	EXPECT_EQ(json, to_workload_cost_estimate_json(estimate));
	EXPECT_EQ(json, to_workload_cost_estimate_json(
	                    estimate_workload_cost(profile, classify_profile(profile, 1u))));

	const char* expected[] = {
	    "\"schema\":1",
	    "\"valid\":true",
	    "\"decision\":\"allow_offload\"",
	    "\"category\":\"data_parallel\"",
	    "\"backend\":\"prefer_cuda\"",
	    "\"workload\":\"synthetic.data_parallel\"",
	    "\"cpu_costs\"",
	    "\"decode\":100",
	    "\"execute\":455",
	    "\"memory\":4",
	    "\"offload_costs\"",
	    "\"submission\":32",
	    "\"transfer\":11",
	    "\"kernel\":103",
	    "\"synchronization\":4",
	    "\"totals\"",
	    "\"benefit_units\":409",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",       "\"us\"",        "\"ms\"",  "\"hz\"",
	    "\"fps\"",  "\"gpu\"",      "\"cuda_runtime\"", "\"latency\"", "\"speedup\"",
	    "\"utilization\"", "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
