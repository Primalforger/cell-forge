#include "../../src/accelerator/classifier/workload_classifier.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

using namespace cellforge;

namespace {

WorkloadProfile make_profile(std::uint64_t instructions, std::uint64_t scalar,
                             std::uint64_t vector, std::uint64_t branch, std::uint64_t memory,
                             std::uint64_t dma, std::uint64_t synchronization,
                             std::uint64_t other, std::uint64_t tasks)
{
	return make_workload_profile("synthetic.classifier", 0x9e3779b97f4a7c15ull, instructions,
	                             scalar, vector, branch, memory, dma, synchronization, other, 64u,
	                             instructions * 4u, instructions * 2u, 256u, tasks);
}

}

TEST(WorkloadClassifier, ClassifiesShortWorkloadsAsCpu)
{
	const WorkloadProfile profile = make_profile(16u, 10u, 4u, 0u, 0u, 0u, 0u, 2u, 8u);
	const WorkloadClassification classification =
	    classify_workload(make_workload_classification_context(profile, 8u));
	EXPECT_TRUE(workload_profile_valid(profile));
	EXPECT_TRUE(workload_classification_valid(classification));
	EXPECT_EQ(classification.category, WorkloadCategory::short_workload);
	EXPECT_EQ(classification.backend, WorkloadBackendAdvice::prefer_cpu);
	EXPECT_EQ(classification.instruction_count, 16u);
	EXPECT_EQ(classification.vector_density_percent, 25u);
	EXPECT_TRUE(workload_is_short(profile.instruction_count));
}

TEST(WorkloadClassifier, ClassifiesBranchHeavyWorkloadsAsCpu)
{
	const WorkloadProfile profile = make_profile(100u, 70u, 0u, 15u, 0u, 0u, 0u, 15u, 8u);
	const WorkloadClassification classification =
	    classify_workload(make_workload_classification_context(profile, 8u));
	EXPECT_TRUE(workload_classification_valid(classification));
	EXPECT_EQ(classification.category, WorkloadCategory::branch_heavy);
	EXPECT_EQ(classification.backend, WorkloadBackendAdvice::prefer_cpu);
	EXPECT_EQ(classification.branch_instruction_count, 15u);
	EXPECT_EQ(classification.branch_density_percent, 15u);
	EXPECT_TRUE(workload_is_branch_heavy(classification.branch_density_percent));
}

TEST(WorkloadClassifier, ClassifiesSynchronizationHeavyWorkloadsAsCpu)
{
	const WorkloadProfile profile = make_profile(100u, 70u, 0u, 0u, 0u, 0u, 12u, 18u, 8u);
	const WorkloadClassification classification =
	    classify_workload(make_workload_classification_context(profile, 8u));
	EXPECT_TRUE(workload_classification_valid(classification));
	EXPECT_EQ(classification.category, WorkloadCategory::synchronization_heavy);
	EXPECT_EQ(classification.backend, WorkloadBackendAdvice::prefer_cpu);
	EXPECT_EQ(classification.synchronization_instruction_count, 12u);
	EXPECT_EQ(classification.synchronization_density_percent, 12u);
	EXPECT_TRUE(workload_is_synchronization_heavy(classification.synchronization_density_percent));
}

TEST(WorkloadClassifier, ClassifiesDataParallelWorkloadsForCudaAndBatch)
{
	const WorkloadProfile profile = make_profile(100u, 20u, 60u, 2u, 10u, 5u, 1u, 2u, 8u);
	const WorkloadClassification single =
	    classify_workload(make_workload_classification_context(profile, 1u));
	const WorkloadClassification batch =
	    classify_workload(make_workload_classification_context(profile, 4u));
	EXPECT_TRUE(workload_classification_valid(single));
	EXPECT_TRUE(workload_classification_valid(batch));
	EXPECT_EQ(single.category, WorkloadCategory::data_parallel);
	EXPECT_EQ(single.backend, WorkloadBackendAdvice::prefer_cuda);
	EXPECT_EQ(batch.backend, WorkloadBackendAdvice::prefer_cuda_batch);
	EXPECT_EQ(single.vector_density_percent, 60u);
	EXPECT_TRUE(workload_is_data_parallel(single.vector_density_percent,
	                                      single.independent_task_count));
}

TEST(WorkloadClassifier, RejectsInvalidProfilesAndEmitsStableTimingFreeJson)
{
	const WorkloadProfile profile = make_profile(100u, 20u, 60u, 2u, 10u, 5u, 1u, 2u, 8u);
	const WorkloadClassification rejected =
	    classify_workload(make_workload_classification_context(WorkloadProfile{}, 0u));
	EXPECT_FALSE(rejected.valid);
	EXPECT_FALSE(workload_classification_valid(rejected));
	EXPECT_EQ(rejected.category, WorkloadCategory::invalid_profile);
	EXPECT_EQ(rejected.backend, WorkloadBackendAdvice::reject_invalid_profile);
	EXPECT_FALSE(classify_workload(make_workload_classification_context(
	                 profile, kWorkloadClassMaxSimilarWorkloads + 1u))
	                 .valid);

	const WorkloadClassification classification =
	    classify_workload(make_workload_classification_context(profile, 1u));
	const std::string json = to_workload_classification_json(classification);
	EXPECT_EQ(json, to_workload_classification_json(classification));
	EXPECT_EQ(json, to_workload_classification_json(
	                    classify_workload(make_workload_classification_context(profile, 1u))));

	const char* expected[] = {
	    "\"schema\":1",
	    "\"valid\":true",
	    "\"category\":\"data_parallel\"",
	    "\"backend\":\"prefer_cuda\"",
	    "\"workload\":\"synthetic.classifier\"",
	    "\"densities_percent\"",
	    "\"branch\":2",
	    "\"synchronization\":1",
	    "\"vector\":60",
	    "\"independent_tasks\":8",
	    "\"similar_workloads\":1",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",   "\"us\"",       "\"ms\"",     "\"hz\"",
	    "\"fps\"",  "\"gpu\"",  "\"latency\"",  "\"speedup\"", "\"utilization\"",
	    "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
