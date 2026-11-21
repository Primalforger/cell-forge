#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge {

enum class WorkloadBufferKind : std::uint8_t
{
	input,
	output,
};

struct WorkloadBufferDescriptor
{
	std::string name;
	WorkloadBufferKind kind = WorkloadBufferKind::input;
	std::uint64_t bytes = 0;
	std::uint64_t alignment = 1;
};

struct WorkloadIOInterface
{
	std::vector<WorkloadBufferDescriptor> inputs;
	std::vector<WorkloadBufferDescriptor> outputs;
};

struct WorkloadExecutionRequest
{
	std::string workload;
	std::string backend;
	std::uint64_t input_bytes = 0;
	std::uint64_t output_bytes = 0;
	std::uint64_t launch_count = 0;
	std::uint64_t block_count = 0;
	std::uint64_t thread_count = 0;
	std::uint64_t execution_steps = 0;
};

struct WorkloadExecutionPlan
{
	bool valid = false;
	std::string workload;
	std::string backend;
	std::uint64_t launch_units = 0;
	std::uint64_t input_transfer_units = 0;
	std::uint64_t output_transfer_units = 0;
	std::uint64_t block_units = 0;
	std::uint64_t thread_units = 0;
	std::uint64_t execution_units = 0;
	std::uint64_t total_units = 0;
};

inline bool operator==(const WorkloadExecutionPlan& lhs, const WorkloadExecutionPlan& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload &&
	       lhs.backend == rhs.backend && lhs.launch_units == rhs.launch_units &&
	       lhs.input_transfer_units == rhs.input_transfer_units &&
	       lhs.output_transfer_units == rhs.output_transfer_units &&
	       lhs.block_units == rhs.block_units && lhs.thread_units == rhs.thread_units &&
	       lhs.execution_units == rhs.execution_units && lhs.total_units == rhs.total_units;
}

class WorkloadExecutionAdapter
{
public:
	virtual ~WorkloadExecutionAdapter() = default;
	virtual WorkloadExecutionPlan plan(const WorkloadExecutionRequest& request) const = 0;
};

inline bool workload_buffer_valid(const WorkloadBufferDescriptor& buffer)
{
	return !buffer.name.empty() && buffer.bytes != 0 && buffer.alignment != 0 &&
	       (buffer.alignment & (buffer.alignment - 1)) == 0;
}

inline std::uint64_t workload_transfer_units(std::uint64_t bytes, std::uint64_t block_bytes)
{
	if (bytes == 0)
	{
		return 0;
	}
	return 1 + (bytes + block_bytes - 1) / block_bytes;
}

inline bool workload_io_valid(const WorkloadIOInterface& io)
{
	if (io.inputs.empty() || io.outputs.empty())
	{
		return false;
	}
	for (const auto& buffer : io.inputs)
	{
		if (!workload_buffer_valid(buffer) || buffer.kind != WorkloadBufferKind::input)
		{
			return false;
		}
	}
	for (const auto& buffer : io.outputs)
	{
		if (!workload_buffer_valid(buffer) || buffer.kind != WorkloadBufferKind::output)
		{
			return false;
		}
	}
	return true;
}

inline std::uint64_t workload_input_bytes(const WorkloadIOInterface& io)
{
	std::uint64_t bytes = 0;
	for (const auto& buffer : io.inputs)
	{
		bytes += buffer.bytes;
	}
	return bytes;
}

inline std::uint64_t workload_output_bytes(const WorkloadIOInterface& io)
{
	std::uint64_t bytes = 0;
	for (const auto& buffer : io.outputs)
	{
		bytes += buffer.bytes;
	}
	return bytes;
}

inline std::string workload_interface_json_escape(std::string_view value)
{
	std::string escaped;
	escaped.reserve(value.size());
	for (const char ch : value)
	{
		if (ch == '"' || ch == '\\')
		{
			escaped.push_back('\\');
		}
		escaped.push_back(ch);
	}
	return escaped;
}

inline std::string to_workload_io_json(const WorkloadIOInterface& io)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (workload_io_valid(io) ? "true" : "false")
	    << ",\"inputs\":[";
	for (std::size_t i = 0; i < io.inputs.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << "{\"name\":\"" << workload_interface_json_escape(io.inputs[i].name)
		    << "\",\"bytes\":" << io.inputs[i].bytes
		    << ",\"alignment\":" << io.inputs[i].alignment << '}';
	}
	out << "],\"outputs\":[";
	for (std::size_t i = 0; i < io.outputs.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << "{\"name\":\"" << workload_interface_json_escape(io.outputs[i].name)
		    << "\",\"bytes\":" << io.outputs[i].bytes
		    << ",\"alignment\":" << io.outputs[i].alignment << '}';
	}
	out << "],\"total_input_bytes\":" << workload_input_bytes(io)
	    << ",\"total_output_bytes\":" << workload_output_bytes(io) << '}';
	return out.str();
}

inline bool workload_execution_request_valid(const WorkloadExecutionRequest& request)
{
	return !request.workload.empty() && !request.backend.empty() && request.launch_count != 0 &&
	       request.block_count != 0 && request.thread_count != 0 && request.execution_steps != 0;
}

inline std::string to_workload_execution_plan_json(const WorkloadExecutionPlan& plan)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (plan.valid ? "true" : "false")
	    << ",\"workload\":\"" << workload_interface_json_escape(plan.workload)
	    << "\",\"backend\":\"" << workload_interface_json_escape(plan.backend)
	    << "\",\"work_units\":{\"launch\":" << plan.launch_units
	    << ",\"input_transfer\":" << plan.input_transfer_units
	    << ",\"output_transfer\":" << plan.output_transfer_units
	    << ",\"block\":" << plan.block_units << ",\"thread\":" << plan.thread_units
	    << ",\"execution\":" << plan.execution_units
	    << ",\"total\":" << plan.total_units << "}}";
	return out.str();
}

class BoundedWorkloadExecutionAdapter final : public WorkloadExecutionAdapter
{
public:
	explicit BoundedWorkloadExecutionAdapter(std::uint64_t transfer_block_bytes = 16,
	                                         std::uint64_t max_work_units = 64)
	    : transfer_block_bytes_(transfer_block_bytes), max_work_units_(max_work_units)
	{
	}

	WorkloadExecutionPlan plan(const WorkloadExecutionRequest& request) const override
	{
		WorkloadExecutionPlan result;
		if (!workload_execution_request_valid(request) || transfer_block_bytes_ == 0 ||
		    max_work_units_ == 0)
		{
			return result;
		}

		result.valid = true;
		result.workload = request.workload;
		result.backend = request.backend;
		result.launch_units = request.launch_count;
		result.input_transfer_units =
		    workload_transfer_units(request.input_bytes, transfer_block_bytes_);
		result.output_transfer_units =
		    workload_transfer_units(request.output_bytes, transfer_block_bytes_);
		result.block_units = request.block_count;
		result.thread_units = request.thread_count;
		result.execution_units = request.execution_steps;
		result.total_units = result.launch_units + result.input_transfer_units +
		                     result.output_transfer_units + result.block_units +
		                     result.thread_units + result.execution_units;
		if (result.total_units > max_work_units_)
		{
			return WorkloadExecutionPlan{};
		}
		return result;
	}

private:
	std::uint64_t transfer_block_bytes_;
	std::uint64_t max_work_units_;
};

}
