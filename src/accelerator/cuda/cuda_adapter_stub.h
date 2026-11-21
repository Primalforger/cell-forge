#pragma once

#include "../adapter/execution_adapter.h"

#ifndef CELLFORGE_BUILD_CUDA
#define CELLFORGE_BUILD_CUDA 0
#endif

namespace cellforge {

class CudaAdapterStub final : public ExecutionAdapter
{
public:
	ExecutionAdapterDescriptor descriptor() const override
	{
		ExecutionAdapterDescriptor descriptor;
		descriptor.backend = "cuda";
		descriptor.state = ExecutionAdapterState::unavailable;
#if CELLFORGE_BUILD_CUDA == 0
		descriptor.reason = "disabled_at_build";
#else
		descriptor.reason = "stub_only";
#endif
		return descriptor;
	}
};

inline bool register_cuda_adapter_stub(ExecutionAdapterRegistry& registry)
{
	return registry.add(CudaAdapterStub{});
}

}
