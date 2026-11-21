#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge {

enum class ExecutionAdapterState : std::uint8_t
{
	available,
	unavailable,
};

struct ExecutionAdapterDescriptor
{
	std::string backend;
	ExecutionAdapterState state = ExecutionAdapterState::unavailable;
	std::string reason;
};

inline bool operator==(const ExecutionAdapterDescriptor& lhs,
                       const ExecutionAdapterDescriptor& rhs)
{
	return lhs.backend == rhs.backend &&
	       lhs.state == rhs.state &&
	       lhs.reason == rhs.reason;
}

class ExecutionAdapter
{
public:
	virtual ~ExecutionAdapter() = default;
	virtual ExecutionAdapterDescriptor descriptor() const = 0;
};

class ExecutionAdapterRegistry
{
public:
	bool add(const ExecutionAdapter& adapter)
	{
		const ExecutionAdapterDescriptor descriptor = adapter.descriptor();
		for (const auto& existing : descriptors_) {
			if (existing.backend == descriptor.backend) {
				return false;
			}
		}
		descriptors_.push_back(descriptor);
		return true;
	}

	const ExecutionAdapterDescriptor* find(std::string_view backend) const
	{
		for (const auto& descriptor : descriptors_) {
			if (descriptor.backend == backend) {
				return &descriptor;
			}
		}
		return nullptr;
	}

	bool available(std::string_view backend) const
	{
		const ExecutionAdapterDescriptor* descriptor = find(backend);
		return descriptor != nullptr &&
		       descriptor->state == ExecutionAdapterState::available;
	}

	const std::vector<ExecutionAdapterDescriptor>& descriptors() const
	{
		return descriptors_;
	}

private:
	std::vector<ExecutionAdapterDescriptor> descriptors_;
};

class CpuExecutionAdapter final : public ExecutionAdapter
{
public:
	ExecutionAdapterDescriptor descriptor() const override
	{
		ExecutionAdapterDescriptor descriptor;
		descriptor.backend = "cpu";
		descriptor.state = ExecutionAdapterState::available;
		descriptor.reason = "available";
		return descriptor;
	}
};

inline ExecutionAdapterRegistry make_cpu_execution_adapter_registry()
{
	ExecutionAdapterRegistry registry;
	registry.add(CpuExecutionAdapter{});
	return registry;
}

}
