#include "../../src/accelerator/cost/cuda_workload_cost_model.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kTestProgramDigest = 0x9e3779b97f4a7c15ull;

std::array<std::uint64_t, kCudaStateDomainCount> matching_digests()
{
	return {
	    0x1111111111111111ull,
	    0x2222222222222222ull,
	    0x3333333333333333ull,
	    0x4444444444444444ull,
	    0x5555555555555555ull,
	    0x6666666666666666ull,
	};
}

std::array<std::uint32_t, kCudaStateDomainCount> matching_word_counts()
{
	return {4u, 8u, 16u, 2u, 1u, 1u};
}

std::array<CudaBackendResult, kCudaComparisonBackendCount> matching_results()
{
	std::array<CudaBackendResult, kCudaComparisonBackendCount> results{};
	for (std::size_t i = 0; i < kCudaComparisonBackendCount; ++i)
	{
		results[i] = make_cuda_backend_result(kCudaComparisonBackends[i], "benchmark_a.vector_add",
		                                      kTestProgramDigest, 12u, 42u, matching_digests(),
		                                      matching_word_counts());
	}
	return results;
}

CudaResultComparison matching_comparison()
{
	return compare_cuda_results(matching_results());
}

CudaCostSample profitable_sample()
{
	return make_cuda_cost_sample("benchmark_a.vector_add", kTestProgramDigest, 12u, 42u, 12u, 20u,
	                             8u, 4u, 6u, 2u, 8u);
}

}

TEST(CudaWorkloadCostModel, SeparatesCostsAndAllowsStrictBenefit)
{
	const CudaCostSample sample = profitable_sample();
	EXPECT_TRUE(cuda_cost_sample_valid(sample));
	EXPECT_EQ(sample.cpu_total_units, 40u);
	EXPECT_EQ(sample.offload_total_units, 20u);
	EXPECT_EQ(sample, profitable_sample());

	const CudaOffloadEvaluation evaluation = evaluate_cuda_offload(sample, matching_comparison());
	EXPECT_TRUE(evaluation.valid);
	EXPECT_EQ(evaluation.decision, CudaOffloadDecision::allow_offload);
	EXPECT_EQ(evaluation.launch_units, 4u);
	EXPECT_EQ(evaluation.copy_units, 6u);
	EXPECT_EQ(evaluation.synchronization_units, 2u);
	EXPECT_EQ(evaluation.kernel_units, 8u);
	EXPECT_EQ(evaluation.cpu_total_units, 40u);
	EXPECT_EQ(evaluation.offload_total_units, 20u);
	EXPECT_EQ(evaluation.benefit_units, 20u);
	EXPECT_EQ(evaluation, evaluate_cuda_offload(sample, matching_comparison()));
}

TEST(CudaWorkloadCostModel, RejectsEqualOrHigherOffloadCost)
{
	const CudaResultComparison comparison = matching_comparison();
	const CudaCostSample equal =
	    make_cuda_cost_sample("benchmark_a.vector_add", kTestProgramDigest, 12u, 42u, 12u, 20u, 8u,
	                          4u, 6u, 2u, 28u);
	const CudaCostSample higher =
	    make_cuda_cost_sample("benchmark_a.vector_add", kTestProgramDigest, 12u, 42u, 12u, 20u, 8u,
	                          4u, 6u, 2u, 30u);

	const CudaOffloadEvaluation equal_evaluation = evaluate_cuda_offload(equal, comparison);
	EXPECT_TRUE(equal_evaluation.valid);
	EXPECT_EQ(equal_evaluation.decision, CudaOffloadDecision::reject_unprofitable_offload);
	EXPECT_EQ(equal_evaluation.benefit_units, 0u);

	const CudaOffloadEvaluation higher_evaluation = evaluate_cuda_offload(higher, comparison);
	EXPECT_TRUE(higher_evaluation.valid);
	EXPECT_EQ(higher_evaluation.decision, CudaOffloadDecision::reject_unprofitable_offload);
	EXPECT_EQ(higher_evaluation.benefit_units, 0u);
}

TEST(CudaWorkloadCostModel, RejectsInvalidCostSamples)
{
	const CudaResultComparison comparison = matching_comparison();
	const CudaOffloadEvaluation empty = evaluate_cuda_offload(CudaCostSample{}, comparison);
	EXPECT_FALSE(empty.valid);
	EXPECT_EQ(empty.decision, CudaOffloadDecision::reject_invalid_sample);

	EXPECT_FALSE(cuda_cost_sample_valid(make_cuda_cost_sample("", kTestProgramDigest, 12u, 42u, 12u,
	                                                          20u, 8u, 4u, 6u, 2u, 8u)));
	EXPECT_FALSE(cuda_cost_sample_valid(make_cuda_cost_sample(
	    "benchmark_a.vector_add", kTestProgramDigest, 12u, 42u, 12u, 20u, 8u, 0u, 6u, 2u, 8u)));
	EXPECT_FALSE(cuda_cost_sample_valid(make_cuda_cost_sample(
	    "benchmark_a.vector_add", kTestProgramDigest, 12u, 42u, 12u, 20u, 8u, 4u, 6u, 2u,
	    kCudaMaxCostPhaseUnits + 1u)));
	EXPECT_FALSE(cuda_cost_sample_valid(make_cuda_cost_sample(
	    "benchmark_a.vector_add", kTestProgramDigest, 12u, 42u, std::numeric_limits<std::uint64_t>::max(),
	    1u, 8u, 4u, 6u, 2u, 8u)));

	CudaCostSample corrupted = profitable_sample();
	corrupted.cpu_total_units += 1u;
	EXPECT_FALSE(cuda_cost_sample_valid(corrupted));
	EXPECT_EQ(evaluate_cuda_offload(corrupted, comparison).decision,
	          CudaOffloadDecision::reject_invalid_sample);
}

TEST(CudaWorkloadCostModel, RejectsMissingFailedOrMismatchedComparisons)
{
	const CudaCostSample sample = profitable_sample();
	EXPECT_EQ(evaluate_cuda_offload(sample, CudaResultComparison{}).decision,
	          CudaOffloadDecision::reject_missing_comparison);

	auto mismatched_results = matching_results();
	mismatched_results[2].states[static_cast<std::size_t>(CudaStateDomain::memory)].digest =
	    0xaaaaaaaaaaaaaaaau;
	const CudaResultComparison mismatched = compare_cuda_results(mismatched_results);
	EXPECT_TRUE(mismatched.valid);
	EXPECT_FALSE(mismatched.match);
	EXPECT_EQ(evaluate_cuda_offload(sample, mismatched).decision,
	          CudaOffloadDecision::reject_result_mismatch);

	const CudaCostSample different_sample =
	    make_cuda_cost_sample("benchmark_a.vector_add", kTestProgramDigest + 1u, 12u, 42u, 12u, 20u,
	                          8u, 4u, 6u, 2u, 8u);
	EXPECT_EQ(evaluate_cuda_offload(different_sample, matching_comparison()).decision,
	          CudaOffloadDecision::reject_metadata_mismatch);
}

TEST(CudaWorkloadCostModel, JsonIsStableAndCostsAreSeparate)
{
	const CudaOffloadEvaluation evaluation = evaluate_cuda_offload(profitable_sample(),
	                                                               matching_comparison());
	const std::string json = to_cuda_offload_evaluation_json(evaluation);
	EXPECT_EQ(json, to_cuda_offload_evaluation_json(evaluation));
	EXPECT_EQ(json,
	          to_cuda_offload_evaluation_json(evaluate_cuda_offload(profitable_sample(),
	                                                                 matching_comparison())));

	const char* expected[] = {
	    "\"schema\":1",
	    "\"valid\":true",
	    "\"decision\":\"allow_offload\"",
	    "\"workload\":\"benchmark_a.vector_add\"",
	    "\"program_digest\":11400714819323198485",
	    "\"steps\":12",
	    "\"signal\":42",
	    "\"costs\"",
	    "\"cpu_decode\":12",
	    "\"cpu_execute\":20",
	    "\"cpu_memory\":8",
	    "\"launch\":4",
	    "\"copy\":6",
	    "\"synchronization\":2",
	    "\"kernel\":8",
	    "\"totals\"",
	    "\"cpu\":40",
	    "\"offload\":20",
	    "\"benefit_units\":20",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"", "\"us\"",       "\"ms\"",     "\"hz\"",
	    "\"fps\"",  "\"gpu\"", "\"latency\"", "\"speedup\"", "\"utilization\"",
	    "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}

	EXPECT_EQ(cuda_offload_decision_name(CudaOffloadDecision::reject_invalid_sample),
	          "reject_invalid_sample");
	EXPECT_EQ(cuda_offload_decision_name(CudaOffloadDecision::reject_missing_comparison),
	          "reject_missing_comparison");
	EXPECT_EQ(cuda_offload_decision_name(CudaOffloadDecision::reject_result_mismatch),
	          "reject_result_mismatch");
	EXPECT_EQ(cuda_offload_decision_name(CudaOffloadDecision::reject_metadata_mismatch),
	          "reject_metadata_mismatch");
	EXPECT_EQ(cuda_offload_decision_name(CudaOffloadDecision::reject_unprofitable_offload),
	          "reject_unprofitable_offload");
	EXPECT_EQ(cuda_offload_decision_name(CudaOffloadDecision::allow_offload), "allow_offload");
}
