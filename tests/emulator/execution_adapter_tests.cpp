#include "runtime_mode.h"
#include "accelerator_fallback.h"

#include "../../src/accelerator/adapter/execution_adapter.h"
#include "../../src/accelerator/cuda/cuda_adapter_stub.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>

namespace {

class StaticExecutionAdapter final : public cellforge::ExecutionAdapter
{
public:
	explicit StaticExecutionAdapter(cellforge::ExecutionAdapterDescriptor descriptor)
		: descriptor_(descriptor)
	{
	}

	cellforge::ExecutionAdapterDescriptor descriptor() const override
	{
		return descriptor_;
	}

private:
	cellforge::ExecutionAdapterDescriptor descriptor_;
};

cellforge::ExecutionAdapterDescriptor make_descriptor(const std::string& backend,
                                                      cellforge::ExecutionAdapterState state,
                                                      const std::string& reason)
{
	cellforge::ExecutionAdapterDescriptor descriptor;
	descriptor.backend = backend;
	descriptor.state = state;
	descriptor.reason = reason;
	return descriptor;
}

}

TEST(ExecutionAdapter, DefaultCpuRegistryExposesOnlyAvailableCpu)
{
	const auto registry = cellforge::make_cpu_execution_adapter_registry();
	ASSERT_EQ(registry.descriptors().size(), 1);
	EXPECT_EQ(registry.descriptors()[0],
	          make_descriptor("cpu", cellforge::ExecutionAdapterState::available, "available"));

	const auto* cpu = registry.find("cpu");
	ASSERT_NE(cpu, nullptr);
	EXPECT_EQ(*cpu, registry.descriptors()[0]);
	EXPECT_EQ(registry.find("cuda"), nullptr);
	EXPECT_EQ(registry.find("adaptive"), nullptr);
	EXPECT_TRUE(registry.available("cpu"));
	EXPECT_FALSE(registry.available("cuda"));
	EXPECT_FALSE(registry.available("adaptive"));
}

TEST(ExecutionAdapter, RegistryRejectsDuplicateBackends)
{
	auto registry = cellforge::make_cpu_execution_adapter_registry();
	EXPECT_FALSE(registry.add(cellforge::CpuExecutionAdapter{}));
	ASSERT_EQ(registry.descriptors().size(), 1);
	EXPECT_EQ(registry.descriptors()[0],
	          make_descriptor("cpu", cellforge::ExecutionAdapterState::available, "available"));
}

TEST(ExecutionAdapter, RegistryLookupIsStableAndDoesNotMutate)
{
	auto registry = cellforge::make_cpu_execution_adapter_registry();
	ASSERT_TRUE(registry.add(StaticExecutionAdapter(
	    make_descriptor("alpha", cellforge::ExecutionAdapterState::available, "alpha-ready"))));
	ASSERT_TRUE(registry.add(StaticExecutionAdapter(
	    make_descriptor("beta", cellforge::ExecutionAdapterState::unavailable, "beta-blocked"))));

	const auto before = registry.descriptors();
	const auto* alpha = registry.find("alpha");
	ASSERT_NE(alpha, nullptr);
	EXPECT_EQ(alpha->reason, "alpha-ready");
	const auto* beta = registry.find("beta");
	ASSERT_NE(beta, nullptr);
	EXPECT_EQ(beta->state, cellforge::ExecutionAdapterState::unavailable);
	EXPECT_EQ(registry.descriptors(), before);
	EXPECT_TRUE(registry.available("alpha"));
	EXPECT_FALSE(registry.available("beta"));
}

TEST(ExecutionAdapter, RuntimeBackendAvailabilityUsesRegistry)
{
	auto registry = cellforge::make_cpu_execution_adapter_registry();
	EXPECT_TRUE(cellforge::runtime_backend_available("cpu", registry));
	EXPECT_FALSE(cellforge::runtime_backend_available("cuda", registry));
	EXPECT_FALSE(cellforge::runtime_backend_available("adaptive", registry));

	ASSERT_TRUE(registry.add(StaticExecutionAdapter(
	    make_descriptor("test-backend", cellforge::ExecutionAdapterState::available, "ready"))));
	ASSERT_TRUE(registry.add(StaticExecutionAdapter(
	    make_descriptor("blocked-backend", cellforge::ExecutionAdapterState::unavailable, "blocked"))));
	EXPECT_TRUE(cellforge::runtime_backend_available("test-backend", registry));
	EXPECT_FALSE(cellforge::runtime_backend_available("blocked-backend", registry));
}

TEST(ExecutionAdapter, RuntimeReportAvailabilityIsUnchanged)
{
	const auto cpu_config = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::normal, "cpu");
	const std::string cpu_json = cellforge::to_runtime_mode_report_json(cpu_config);
	EXPECT_NE(cpu_json.find("\"backend\":\"cpu\""), std::string::npos);
	EXPECT_NE(cpu_json.find("\"backend_available\":true"), std::string::npos);

	const auto cuda_config = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::gpu_validation, "cuda");
	const std::string cuda_json = cellforge::to_runtime_mode_report_json(cuda_config);
	EXPECT_NE(cuda_json.find("\"backend\":\"cuda\""), std::string::npos);
	EXPECT_NE(cuda_json.find("\"backend_available\":false"), std::string::npos);
}

TEST(CudaAdapterStub, DescriptorIsAlwaysUnavailable)
{
	const auto descriptor = cellforge::CudaAdapterStub{}.descriptor();
	EXPECT_EQ(descriptor.backend, "cuda");
	EXPECT_EQ(descriptor.state, cellforge::ExecutionAdapterState::unavailable);
}

TEST(CudaAdapterStub, ReasonTracksBuildFlagWithoutToolkit)
{
	const auto descriptor = cellforge::CudaAdapterStub{}.descriptor();
#if CELLFORGE_BUILD_CUDA == 0
	EXPECT_EQ(descriptor.reason, "disabled_at_build");
#else
	EXPECT_EQ(descriptor.reason, "stub_only");
#endif
}

TEST(CudaAdapterStub, IsAbsentFromDefaultCpuRegistry)
{
	auto registry = cellforge::make_cpu_execution_adapter_registry();
	EXPECT_EQ(registry.find("cuda"), nullptr);
	ASSERT_TRUE(cellforge::register_cuda_adapter_stub(registry));

	const auto* descriptor = registry.find("cuda");
	ASSERT_NE(descriptor, nullptr);
	EXPECT_EQ(descriptor->state, cellforge::ExecutionAdapterState::unavailable);
	EXPECT_TRUE(registry.available("cpu"));
	EXPECT_FALSE(registry.available("cuda"));
}

TEST(CudaAdapterStub, UnavailableBackendUsesCpuFallback)
{
	cellforge::AcceleratorFallbackPolicy policy;
	const cellforge::Rgba8Snapshot reference{1, 1, {10, 20, 30, 255}};
	const cellforge::AcceleratorWorkloadKey key{
	    "validation.frame", cellforge::CudaAdapterStub{}.descriptor().backend};

	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy,
	    key,
	    cellforge::AcceleratorTolerance{},
	    [&]() -> std::optional<cellforge::Rgba8Snapshot> { return reference; },
	    []() -> std::optional<cellforge::Rgba8Snapshot> { return std::nullopt; },
	    [](const cellforge::Rgba8Snapshot& cpu, const cellforge::Rgba8Snapshot& candidate) {
		    return cellforge::validate_rgba8(cpu, candidate, cellforge::AcceleratorTolerance{});
	    });

	ASSERT_TRUE(result.ok);
	EXPECT_TRUE(result.used_cpu_fallback);
	EXPECT_FALSE(result.used_accelerator);
	EXPECT_EQ(result.output.rgba8, reference.rgba8);
	EXPECT_EQ(result.diagnostic.reason, "accelerator_unavailable");
	EXPECT_TRUE(policy.enabled(key));
	ASSERT_EQ(policy.diagnostics().size(), 1);
	EXPECT_EQ(policy.diagnostics()[0].status, "cpu_fallback");
}
