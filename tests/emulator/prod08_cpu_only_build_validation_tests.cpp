#include "../../src/emulator/cpu_only_build_validation.h"

#include <gtest/gtest.h>

using namespace cellforge;

namespace {

class AvailableCudaAdapter final : public ExecutionAdapter
{
public:
	ExecutionAdapterDescriptor descriptor() const override
	{
		ExecutionAdapterDescriptor descriptor;
		descriptor.backend = "cuda";
		descriptor.state = ExecutionAdapterState::available;
		descriptor.reason = "test_available";
		return descriptor;
	}
};

class UnavailableCpuAdapter final : public ExecutionAdapter
{
public:
	ExecutionAdapterDescriptor descriptor() const override
	{
		ExecutionAdapterDescriptor descriptor;
		descriptor.backend = "cpu";
		descriptor.state = ExecutionAdapterState::unavailable;
		descriptor.reason = "test_unavailable";
		return descriptor;
	}
};

}

TEST(CpuOnlyBuildValidation, AcceptsCpuOnlyBuildWithCudaGap)
{
	const CpuOnlyBuildReport report = evaluate_cpu_only_build(make_cpu_only_build_evidence());

	EXPECT_TRUE(cpu_only_build_evidence_valid(make_cpu_only_build_evidence()));
	EXPECT_TRUE(report.valid);
	EXPECT_EQ(report.decision, CpuOnlyBuildDecision::accept_cpu_only);
	EXPECT_TRUE(report.modular_seams_preserved);
	EXPECT_TRUE(report.cpu_adapter_available);
	EXPECT_FALSE(report.cuda_adapter_available);
	EXPECT_FALSE(report.cuda_gap.empty());
	EXPECT_EQ(report.cpu_selection, "cpu-interpreter");
	EXPECT_EQ(report.cpu_jit_selection, "cpu-jit");
	EXPECT_EQ(report.cuda_selection, "cpu-interpreter");
	EXPECT_EQ(report.batched_cuda_selection, "cpu-interpreter");
	EXPECT_TRUE(report.cpu_fallback_preserved);
	EXPECT_EQ(report.cuda_build_enabled, CELLFORGE_BUILD_CUDA != 0);
	EXPECT_EQ(report, evaluate_cpu_only_build(make_cpu_only_build_evidence()));
	EXPECT_EQ(to_cpu_only_build_json(report),
	          to_cpu_only_build_json(evaluate_cpu_only_build(make_cpu_only_build_evidence())));
}

TEST(CpuOnlyBuildValidation, RejectsInvalidAndMissingCpuAdapter)
{
	CpuOnlyBuildEvidence invalid = make_cpu_only_build_evidence();
	invalid.valid = false;
	EXPECT_EQ(evaluate_cpu_only_build(invalid).decision,
	          CpuOnlyBuildDecision::reject_invalid_evidence);

	CpuOnlyBuildEvidence missing = make_cpu_only_build_evidence();
	missing.adapters = ExecutionAdapterRegistry{};
	EXPECT_EQ(evaluate_cpu_only_build(missing).decision,
	          CpuOnlyBuildDecision::reject_cpu_adapter_missing);
}

TEST(CpuOnlyBuildValidation, RejectsUnavailableCpuAdapter)
{
	CpuOnlyBuildEvidence unavailable = make_cpu_only_build_evidence();
	unavailable.adapters = ExecutionAdapterRegistry{};
	ASSERT_TRUE(unavailable.adapters.add(UnavailableCpuAdapter{}));
	ASSERT_TRUE(unavailable.adapters.add(CudaAdapterStub{}));
	EXPECT_EQ(evaluate_cpu_only_build(unavailable).decision,
	          CpuOnlyBuildDecision::reject_cpu_adapter_unavailable);
}

TEST(CpuOnlyBuildValidation, RejectsMissingOrAvailableCudaGap)
{
	CpuOnlyBuildEvidence missing = make_cpu_only_build_evidence();
	missing.adapters = make_cpu_execution_adapter_registry();
	EXPECT_EQ(evaluate_cpu_only_build(missing).decision,
	          CpuOnlyBuildDecision::reject_cuda_gap_missing);

	CpuOnlyBuildEvidence available = make_cpu_only_build_evidence();
	available.adapters = make_cpu_execution_adapter_registry();
	ASSERT_TRUE(available.adapters.add(AvailableCudaAdapter{}));
	EXPECT_EQ(evaluate_cpu_only_build(available).decision,
	          CpuOnlyBuildDecision::reject_cuda_gap_missing);
}

TEST(CpuOnlyBuildValidation, RejectsCpuAndCudaSelectionGaps)
{
	CpuOnlyBuildEvidence no_jit = make_cpu_only_build_evidence();
	no_jit.availability.cpu_jit = false;
	EXPECT_EQ(evaluate_cpu_only_build(no_jit).decision,
	          CpuOnlyBuildDecision::reject_cpu_selection);

	CpuOnlyBuildEvidence cuda_enabled = make_cpu_only_build_evidence();
	cuda_enabled.availability.cuda = true;
	EXPECT_EQ(evaluate_cpu_only_build(cuda_enabled).decision,
	          CpuOnlyBuildDecision::reject_cuda_fallback);

	CpuOnlyBuildEvidence batched_enabled = make_cpu_only_build_evidence();
	batched_enabled.availability.batched_cuda = true;
	EXPECT_EQ(evaluate_cpu_only_build(batched_enabled).decision,
	          CpuOnlyBuildDecision::reject_cuda_fallback);
}
