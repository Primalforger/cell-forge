#include "../../src/accelerator/generation/cuda_safe_execution_gate.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>

using namespace cellforge;

namespace {

constexpr const char* kWorkload = "synthetic.data_parallel";
constexpr std::uint64_t kProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kProfileDigest = 0xc2b2ae3d27d4eb4full;
constexpr std::uint64_t kComparisonDigest = 0x94d049bb133111ebull;
constexpr std::uint64_t kResultDigest = 0xd6e8feb86659fd93ull;
constexpr std::uint64_t kHardwareHash = 0x5851f42d4c957f2dull;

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

CudaCostSample cost_sample(std::uint64_t kernel_units)
{
	return make_cuda_cost_sample(kWorkload, kProgramDigest, 12u, 42u, 12u, 20u, 8u, 4u, 6u, 2u,
	                             kernel_units);
}

ExperimentalWorkloadFallback fallback_result(bool allowed, std::uint64_t selected_units)
{
	const auto evidence = make_experimental_workload_fallback_evidence(
	    kWorkload, "specialized.data_parallel", ExperimentalWorkloadFamiliarity::known, true,
	    kProgramDigest, kProfileDigest, kComparisonDigest, kResultDigest, kHardwareHash, true,
	    allowed, true, kWorkload, "specialized.data_parallel", kHardwareHash, 40u, selected_units);
	return evaluate_experimental_workload_fallback(evidence);
}

DynamicKernelGenerationGate allowed_generation(bool allow = true)
{
	const auto evidence = make_dynamic_kernel_generation_evidence(
	    kWorkload, "vec.mul.add.generated", kProgramDigest, kProfileDigest, kHardwareHash, 4u,
	    true, true, true, 90u, 80u, 70u, allow ? 50u : 70u, 20u, kResultDigest, kResultDigest);
	return evaluate_dynamic_kernel_generation(evidence);
}

CudaSafeExecutionEvidence gate_evidence(
    bool backend_available = true, bool cpu_fallback_preserved = true,
    bool execution_evidence_complete = true, bool execution_evidence_deterministic = true,
    bool result_comparison_match = true, bool profitable = true, bool fallback_allowed = true,
    bool dynamic_generation_required = false,
    DynamicKernelGenerationGate generation = allowed_generation())
{
	const CudaCostSample sample = cost_sample(profitable ? 8u : 40u);
	return make_cuda_safe_execution_evidence(
	    kWorkload, kProgramDigest, backend_available, cpu_fallback_preserved,
	    execution_evidence_complete, execution_evidence_deterministic, result_comparison_match,
	    evaluate_cuda_offload(sample, matching_comparison()),
	    fallback_result(fallback_allowed, sample.offload_total_units), generation,
	    dynamic_generation_required);
}

}

TEST(CudaSafeExecutionGate, AllowsEligibleOffload)
{
	const CudaSafeExecutionEvidence evidence = gate_evidence();
	const CudaSafeExecutionGate gate = evaluate_cuda_safe_execution(evidence);

	EXPECT_TRUE(cuda_safe_execution_evidence_valid(evidence));
	EXPECT_TRUE(gate.valid);
	EXPECT_EQ(gate.decision, CudaSafeExecutionDecision::allow_eligible_offload);
	EXPECT_EQ(gate.workload, kWorkload);
	EXPECT_EQ(gate.program_digest, kProgramDigest);
	EXPECT_TRUE(gate.offload_allowed);
	EXPECT_TRUE(gate.cpu_fallback_preserved);
	EXPECT_EQ(gate.cpu_cost_units, 40u);
	EXPECT_EQ(gate.offload_cost_units, 20u);
	EXPECT_EQ(gate.benefit_units, 20u);
	EXPECT_EQ(gate.offload_decision, CudaOffloadDecision::allow_offload);
	EXPECT_EQ(gate.fallback_decision, ExperimentalWorkloadFallbackDecision::allow_verified_offload);
	EXPECT_EQ(gate, evaluate_cuda_safe_execution(gate_evidence()));

	const std::string json = to_cuda_safe_execution_json(gate);
	EXPECT_NE(json.find("\"decision\":\"allow_eligible_offload\""), std::string::npos);
	EXPECT_NE(json.find("\"benefit\":20"), std::string::npos);
	EXPECT_EQ(json, to_cuda_safe_execution_json(evaluate_cuda_safe_execution(gate_evidence())));
}

TEST(CudaSafeExecutionGate, RejectsInvalidAndMismatchedEvidence)
{
	const CudaSafeExecutionGate invalid = evaluate_cuda_safe_execution(CudaSafeExecutionEvidence{});
	EXPECT_FALSE(invalid.valid);
	EXPECT_EQ(invalid.decision, CudaSafeExecutionDecision::reject_invalid_evidence);

	CudaSafeExecutionEvidence mismatched = gate_evidence();
	mismatched.workload = "synthetic.other";
	EXPECT_FALSE(cuda_safe_execution_evidence_valid(mismatched));
	EXPECT_FALSE(evaluate_cuda_safe_execution(mismatched).valid);
}

TEST(CudaSafeExecutionGate, RejectsUnavailableBackendAndMissingCpuFallback)
{
	const CudaSafeExecutionGate unavailable =
	    evaluate_cuda_safe_execution(gate_evidence(false, true));
	EXPECT_FALSE(unavailable.valid);
	EXPECT_EQ(unavailable.decision, CudaSafeExecutionDecision::reject_backend_unavailable);

	const CudaSafeExecutionGate missing_fallback =
	    evaluate_cuda_safe_execution(gate_evidence(true, false));
	EXPECT_FALSE(missing_fallback.valid);
	EXPECT_EQ(missing_fallback.decision, CudaSafeExecutionDecision::reject_cpu_fallback_missing);
}

TEST(CudaSafeExecutionGate, RejectsIncompleteEvidenceAndResultMismatch)
{
	const CudaSafeExecutionGate incomplete =
	    evaluate_cuda_safe_execution(gate_evidence(true, true, false));
	EXPECT_EQ(incomplete.decision,
	          CudaSafeExecutionDecision::reject_execution_evidence_incomplete);

	const CudaSafeExecutionGate inconsistent =
	    evaluate_cuda_safe_execution(gate_evidence(true, true, true, false));
	EXPECT_EQ(inconsistent.decision,
	          CudaSafeExecutionDecision::reject_execution_evidence_incomplete);

	const CudaSafeExecutionGate mismatch =
	    evaluate_cuda_safe_execution(gate_evidence(true, true, true, true, false));
	EXPECT_EQ(mismatch.decision, CudaSafeExecutionDecision::reject_result_mismatch);
}

TEST(CudaSafeExecutionGate, EnforcesFallbackBenefitAndDynamicGeneration)
{
	const CudaSafeExecutionGate fallback_required =
	    evaluate_cuda_safe_execution(gate_evidence(true, true, true, true, true, true, false));
	EXPECT_EQ(fallback_required.decision, CudaSafeExecutionDecision::reject_fallback_required);

	const CudaSafeExecutionGate no_benefit =
	    evaluate_cuda_safe_execution(gate_evidence(true, true, true, true, true, false));
	EXPECT_EQ(no_benefit.decision, CudaSafeExecutionDecision::reject_no_end_to_end_benefit);

	const CudaSafeExecutionGate unjustified =
	    evaluate_cuda_safe_execution(gate_evidence(true, true, true, true, true, true, true, true,
	                                               allowed_generation(false)));
	EXPECT_EQ(unjustified.decision,
	          CudaSafeExecutionDecision::reject_dynamic_generation_not_justified);

	const CudaSafeExecutionGate justified = evaluate_cuda_safe_execution(
	    gate_evidence(true, true, true, true, true, true, true, true));
	EXPECT_TRUE(justified.valid);
	EXPECT_EQ(justified.decision, CudaSafeExecutionDecision::allow_eligible_offload);
}
