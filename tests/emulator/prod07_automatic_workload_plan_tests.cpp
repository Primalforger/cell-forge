#include "../../src/accelerator/queue/automatic_workload_plan.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace cellforge;

namespace {

constexpr const char* kWorkload = "synthetic.data_parallel";
constexpr std::uint64_t kProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kComparisonDigest = 0x94d049bb133111ebull;
constexpr std::uint64_t kResultDigest = 0xd6e8feb86659fd93ull;
constexpr std::uint64_t kHardwareHash = 0x5851f42d4c957f2dull;
constexpr std::uint64_t kInputDigest = 0x243f6a8885a308d3ull;
constexpr std::uint64_t kOutputDigest = 0x13198a2e03707344ull;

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

CudaResultComparison matching_comparison()
{
	std::array<CudaBackendResult, kCudaComparisonBackendCount> results{};
	for (std::size_t i = 0; i < kCudaComparisonBackendCount; ++i)
	{
		results[i] = make_cuda_backend_result(kCudaComparisonBackends[i], kWorkload, kProgramDigest,
		                                      12u, 42u, matching_digests(), matching_word_counts());
	}
	return compare_cuda_results(results);
}

CudaCostSample cost_sample(bool profitable)
{
	if (profitable)
	{
		return make_cuda_cost_sample(kWorkload, kProgramDigest, 12u, 42u, 12u, 20u, 8u, 4u, 6u,
		                             2u, 8u);
	}
	return make_cuda_cost_sample(kWorkload, kProgramDigest, 12u, 42u, 4u, 4u, 2u, 4u, 6u, 2u, 28u);
}

ExperimentalWorkloadFallback fallback_result(std::uint64_t cpu_units,
                                             std::uint64_t selected_units)
{
	const auto evidence = make_experimental_workload_fallback_evidence(
	    kWorkload, "specialized.data_parallel", ExperimentalWorkloadFamiliarity::known, true,
	    kProgramDigest, kProfileDigest, kComparisonDigest, kResultDigest, kHardwareHash, true,
	    true, true, kWorkload, "specialized.data_parallel", kHardwareHash, cpu_units,
	    selected_units);
	return evaluate_experimental_workload_fallback(evidence);
}

CudaSafeExecutionGate safety_gate(bool profitable)
{
	const CudaCostSample sample = cost_sample(profitable);
	const auto evidence = make_cuda_safe_execution_evidence(
	    kWorkload, kProgramDigest, true, true, true, true, true,
	    evaluate_cuda_offload(sample, matching_comparison()),
	    fallback_result(sample.cpu_total_units, sample.offload_total_units),
	    DynamicKernelGenerationGate{}, false);
	return evaluate_cuda_safe_execution(evidence);
}

WorkloadClassification classification(WorkloadBackendAdvice advice)
{
	std::uint64_t instruction_count = 8;
	std::uint64_t vector_instruction_count = 0;
	std::uint64_t independent_task_count = 1;
	std::uint64_t similar_workload_count = 1;
	if (advice != WorkloadBackendAdvice::prefer_cpu)
	{
		instruction_count = 100;
		vector_instruction_count = 80;
		independent_task_count = 4;
		similar_workload_count =
		    advice == WorkloadBackendAdvice::prefer_cuda_batch ? 4u : 1u;
	}
	const auto profile = make_workload_profile(
	    kWorkload, kProgramDigest, instruction_count, instruction_count - vector_instruction_count,
	    vector_instruction_count, 0, 0, 0, 0, 0, 128, 128, 128, 128, independent_task_count);
	return classify_workload(make_workload_classification_context(profile, similar_workload_count));
}

WorkloadResultCacheRecord persistent_record(WorkloadBackendAdvice advice)
{
	const auto hardware = make_workload_hardware_config("synthetic", "cuda", "synthetic", 1, 0,
	                                                    1024, 128, 128);
	const auto key = make_workload_result_cache_key(kWorkload, kProgramDigest, kProfileDigest,
	                                                 kComparisonDigest, hardware, kInputDigest,
	                                                 kOutputDigest);
	const std::string_view best_backend = advice == WorkloadBackendAdvice::prefer_cpu
	                                           ? "cpu_jit"
	                                           : (advice == WorkloadBackendAdvice::prefer_cuda
	                                                  ? "cuda"
	                                                  : "cuda_batch");
	if (advice == WorkloadBackendAdvice::prefer_cpu)
	{
		return make_workload_result_cache_record(key, kWorkload, 10u, 40u, 40u, 6u, 2u,
		                                         kResultDigest, 4u);
	}
	if (advice == WorkloadBackendAdvice::prefer_cuda)
	{
		return make_workload_result_cache_record(key, kWorkload, 40u, 20u, 30u, 6u, 2u,
		                                         kResultDigest, 4u);
	}
	return make_workload_result_cache_record(key, kWorkload, 40u, 20u, 15u, 6u, 2u,
	                                          kResultDigest, 4u);
}

WorkloadQueueState queue_state(bool batched)
{
	WorkloadQueueState state;
	state.valid = true;
	state.decision = WorkloadQueueDecision::accept_work;
	state.queued_items = batched ? 2u : 1u;
	state.stream_count = 1u;
	state.batch_count = batched ? 1u : 0u;
	if (batched)
	{
		state.batches.push_back({1u, 0u, {1u, 2u}, 40u});
	}
	return state;
}

AutomaticWorkloadPlanEvidence plan_evidence(WorkloadBackendAdvice advice)
{
	AutomaticWorkloadPlanEvidence evidence;
	evidence.classification = classification(advice);
	evidence.queue = queue_state(advice == WorkloadBackendAdvice::prefer_cuda_batch);
	evidence.persistent = persistent_record(advice);
	evidence.safety = safety_gate(advice != WorkloadBackendAdvice::prefer_cpu);
	evidence.valid = true;
	return evidence;
}

}

TEST(AutomaticWorkloadPlan, SelectsCpuFromClassification)
{
	const AutomaticWorkloadPlanEvidence evidence =
	    plan_evidence(WorkloadBackendAdvice::prefer_cpu);
	const AutomaticWorkloadPlan plan = evaluate_automatic_workload_plan(evidence);

	EXPECT_TRUE(automatic_workload_plan_evidence_valid(evidence));
	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan.decision, AutomaticWorkloadPlanDecision::select_cpu);
	EXPECT_EQ(plan.backend, AutomaticWorkloadBackend::cpu);
	EXPECT_EQ(plan.workload, kWorkload);
	EXPECT_EQ(plan.category, WorkloadCategory::short_workload);
	EXPECT_EQ(plan.advice, WorkloadBackendAdvice::prefer_cpu);
	EXPECT_EQ(plan.persistent_samples, 4u);
	EXPECT_TRUE(plan.cpu_fallback_preserved);
	EXPECT_FALSE(plan.offload_allowed);
	EXPECT_EQ(plan, evaluate_automatic_workload_plan(plan_evidence(WorkloadBackendAdvice::prefer_cpu)));

	const std::string json = to_automatic_workload_plan_json(plan);
	EXPECT_NE(json.find("\"decision\":\"select_cpu\""), std::string::npos);
	EXPECT_NE(json.find("\"backend\":\"cpu_jit\""), std::string::npos);
	EXPECT_EQ(json,
	          to_automatic_workload_plan_json(
	              evaluate_automatic_workload_plan(plan_evidence(WorkloadBackendAdvice::prefer_cpu))));
}

TEST(AutomaticWorkloadPlan, SelectsCudaFromVerifiedEvidence)
{
	const AutomaticWorkloadPlan plan =
	    evaluate_automatic_workload_plan(plan_evidence(WorkloadBackendAdvice::prefer_cuda));

	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan.decision, AutomaticWorkloadPlanDecision::select_cuda);
	EXPECT_EQ(plan.backend, AutomaticWorkloadBackend::cuda);
	EXPECT_EQ(plan.category, WorkloadCategory::data_parallel);
	EXPECT_EQ(plan.advice, WorkloadBackendAdvice::prefer_cuda);
	EXPECT_EQ(plan.batch_count, 0u);
	EXPECT_EQ(plan.cpu_cost_units, 40u);
	EXPECT_EQ(plan.offload_cost_units, 20u);
	EXPECT_EQ(plan.benefit_units, 20u);
	EXPECT_TRUE(plan.offload_allowed);
}

TEST(AutomaticWorkloadPlan, SelectsCudaBatchWithQueueBatches)
{
	const AutomaticWorkloadPlan plan = evaluate_automatic_workload_plan(
	    plan_evidence(WorkloadBackendAdvice::prefer_cuda_batch));

	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan.decision, AutomaticWorkloadPlanDecision::select_cuda_batch);
	EXPECT_EQ(plan.backend, AutomaticWorkloadBackend::cuda_batch);
	EXPECT_EQ(plan.advice, WorkloadBackendAdvice::prefer_cuda_batch);
	EXPECT_EQ(plan.queued_items, 2u);
	EXPECT_EQ(plan.batch_count, 1u);
	EXPECT_NE(to_automatic_workload_plan_json(plan).find("\"batch_count\":1"), std::string::npos);
}

TEST(AutomaticWorkloadPlan, RejectsInvalidAndMismatchedEvidence)
{
	const AutomaticWorkloadPlan invalid = evaluate_automatic_workload_plan(AutomaticWorkloadPlanEvidence{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.decision, AutomaticWorkloadPlanDecision::reject_invalid_evidence);

	AutomaticWorkloadPlanEvidence mismatched =
	    plan_evidence(WorkloadBackendAdvice::prefer_cuda);
	mismatched.persistent.workload = "synthetic.other";
	EXPECT_FALSE(automatic_workload_plan_evidence_valid(mismatched));
	EXPECT_FALSE(evaluate_automatic_workload_plan(mismatched).valid);
}

TEST(AutomaticWorkloadPlan, RejectsUnsafeFallbackQueueAndPersistentEvidence)
{
	AutomaticWorkloadPlanEvidence fallback =
	    plan_evidence(WorkloadBackendAdvice::prefer_cpu);
	fallback.safety.cpu_fallback_preserved = false;
	EXPECT_EQ(evaluate_automatic_workload_plan(fallback).decision,
	          AutomaticWorkloadPlanDecision::reject_fallback_required);

	AutomaticWorkloadPlanEvidence queue = plan_evidence(WorkloadBackendAdvice::prefer_cuda);
	queue.queue.decision = WorkloadQueueDecision::reject_capacity;
	EXPECT_EQ(evaluate_automatic_workload_plan(queue).decision,
	          AutomaticWorkloadPlanDecision::reject_queue_decision);

	AutomaticWorkloadPlanEvidence unsafe = plan_evidence(WorkloadBackendAdvice::prefer_cuda);
	unsafe.safety.offload_allowed = false;
	EXPECT_EQ(evaluate_automatic_workload_plan(unsafe).decision,
	          AutomaticWorkloadPlanDecision::reject_unsafe_selection);

	AutomaticWorkloadPlanEvidence persistent = plan_evidence(WorkloadBackendAdvice::prefer_cuda);
	persistent.persistent.sample_count = 1u;
	EXPECT_EQ(evaluate_automatic_workload_plan(persistent).decision,
	          AutomaticWorkloadPlanDecision::reject_missing_persistent_data);
}
