#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../adapter/workload_execution_interface.h"
#include "../comparison/cuda_result_comparison.h"
#include "../cost/predicted_workload_cost.h"

namespace cellforge {

inline constexpr std::size_t kWorkloadQueueMaxItems = 256;
inline constexpr std::size_t kWorkloadQueueMaxStreams = 16;
inline constexpr std::size_t kWorkloadQueueMaxBatchSize = 16;
inline constexpr std::size_t kWorkloadQueueMaxBuffers = 64;
inline constexpr std::uint64_t kWorkloadQueueMaxWorkUnits = 1000000;
inline constexpr std::uint64_t kWorkloadQueueTransferBytesPerUnit = 64;

enum class WorkloadQueueDecision : std::uint8_t
{
	reject_invalid_context,
	reject_missing_correctness,
	reject_result_mismatch,
	reject_not_eligible,
	reject_capacity,
	accept_work,
};

enum class WorkloadQueueCompletion : std::uint8_t
{
	pending,
	submitted,
	completed,
};

struct WorkloadQueueItem
{
	bool valid = false;
	std::uint64_t sequence = 0;
	std::uint64_t stream = 0;
	WorkloadExecutionRequest request;
	WorkloadExecutionPlan plan;
	CudaResultComparison comparison;
	WorkloadCostEstimate estimate;
	std::vector<std::uint64_t> persistent_buffers;
};

struct WorkloadQueueContext
{
	bool valid = false;
	std::vector<WorkloadQueueItem> items;
	WorkloadIOInterface io;
	std::uint64_t max_batch_size = 0;
	std::uint64_t stream_count = 0;
};

struct WorkloadQueueBatch
{
	std::uint64_t id = 0;
	std::uint64_t stream = 0;
	std::vector<std::uint64_t> items;
	std::uint64_t work_units = 0;
};

struct WorkloadQueueState
{
	bool valid = false;
	WorkloadQueueDecision decision = WorkloadQueueDecision::reject_invalid_context;
	std::vector<WorkloadQueueBatch> batches;
	std::vector<WorkloadQueueCompletion> completions;
	std::uint64_t queued_items = 0;
	std::uint64_t submitted_items = 0;
	std::uint64_t completed_items = 0;
	std::uint64_t batch_count = 0;
	std::uint64_t stream_count = 0;
	std::uint64_t persistent_buffers = 0;
	std::uint64_t reused_buffers = 0;
	std::uint64_t saved_transfer_units = 0;
	std::uint64_t work_units = 0;
};

inline bool operator==(const WorkloadQueueBatch& lhs, const WorkloadQueueBatch& rhs)
{
	return lhs.id == rhs.id && lhs.stream == rhs.stream && lhs.items == rhs.items &&
	       lhs.work_units == rhs.work_units;
}

inline bool operator==(const WorkloadQueueState& lhs, const WorkloadQueueState& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision && lhs.batches == rhs.batches &&
	       lhs.completions == rhs.completions && lhs.queued_items == rhs.queued_items &&
	       lhs.submitted_items == rhs.submitted_items &&
	       lhs.completed_items == rhs.completed_items && lhs.batch_count == rhs.batch_count &&
	       lhs.stream_count == rhs.stream_count && lhs.persistent_buffers == rhs.persistent_buffers &&
	       lhs.reused_buffers == rhs.reused_buffers &&
	       lhs.saved_transfer_units == rhs.saved_transfer_units &&
	       lhs.work_units == rhs.work_units;
}

inline WorkloadQueueItem make_workload_queue_item(
    std::uint64_t sequence, std::uint64_t stream, const WorkloadExecutionRequest& request,
    const WorkloadExecutionPlan& plan, const CudaResultComparison& comparison,
    const WorkloadCostEstimate& estimate, const std::vector<std::uint64_t>& persistent_buffers)
{
	WorkloadQueueItem item;
	item.valid = true;
	item.sequence = sequence;
	item.stream = stream;
	item.request = request;
	item.plan = plan;
	item.comparison = comparison;
	item.estimate = estimate;
	item.persistent_buffers = persistent_buffers;
	return item;
}

inline WorkloadQueueContext make_workload_queue_context(
    const std::vector<WorkloadQueueItem>& items, const WorkloadIOInterface& io,
    std::uint64_t max_batch_size, std::uint64_t stream_count)
{
	WorkloadQueueContext context;
	context.valid = true;
	context.items = items;
	context.io = io;
	context.max_batch_size = max_batch_size;
	context.stream_count = stream_count;
	return context;
}

inline bool workload_queue_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& out)
{
	if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs)
	{
		return false;
	}
	out = lhs + rhs;
	return true;
}

inline bool workload_queue_ceil_div(std::uint64_t value, std::uint64_t divisor,
                                    std::uint64_t& out)
{
	if (divisor == 0 || value > std::numeric_limits<std::uint64_t>::max() - (divisor - 1u))
	{
		return false;
	}
	out = (value + divisor - 1u) / divisor;
	return true;
}

inline bool workload_queue_plan_matches_request(const WorkloadExecutionRequest& request,
                                                const WorkloadExecutionPlan& plan)
{
	if (!workload_execution_request_valid(request) || !plan.valid ||
	    plan.workload != request.workload || plan.backend != request.backend ||
	    plan.launch_units != request.launch_count || plan.block_units != request.block_count ||
	    plan.thread_units != request.thread_count ||
	    plan.execution_units != request.execution_steps)
	{
		return false;
	}
	std::uint64_t total = 0;
	return workload_queue_add(plan.launch_units, plan.input_transfer_units, total) &&
	       workload_queue_add(total, plan.output_transfer_units, total) &&
	       workload_queue_add(total, plan.block_units, total) &&
	       workload_queue_add(total, plan.thread_units, total) &&
	       workload_queue_add(total, plan.execution_units, total) && total == plan.total_units;
}

inline std::size_t workload_queue_buffer_count(const WorkloadQueueContext& context)
{
	return context.io.inputs.size() + context.io.outputs.size();
}

inline bool workload_queue_buffer_bytes(const WorkloadQueueContext& context, std::uint64_t id,
                                        std::uint64_t& bytes)
{
	const std::size_t count = workload_queue_buffer_count(context);
	if (id == 0 || id > count)
	{
		return false;
	}
	const std::size_t index = static_cast<std::size_t>(id - 1u);
	bytes = index < context.io.inputs.size() ? context.io.inputs[index].bytes
	                                         : context.io.outputs[index - context.io.inputs.size()].bytes;
	return bytes != 0;
}

inline bool workload_queue_item_valid(const WorkloadQueueItem& item,
                                      const WorkloadQueueContext& context)
{
	if (!item.valid || item.sequence == 0 || item.sequence > kWorkloadQueueMaxItems ||
	    item.stream == 0 || item.stream > context.stream_count ||
	    !workload_queue_plan_matches_request(item.request, item.plan) ||
	    item.persistent_buffers.size() > kWorkloadQueueMaxBuffers)
	{
		return false;
	}
	const std::size_t buffer_count = workload_queue_buffer_count(context);
	for (const std::uint64_t id : item.persistent_buffers)
	{
		if (id == 0 || id > buffer_count)
		{
			return false;
		}
	}
	return true;
}

inline bool workload_queue_context_valid(const WorkloadQueueContext& context)
{
	if (!context.valid || context.items.empty() || context.items.size() > kWorkloadQueueMaxItems ||
	    context.stream_count == 0 || context.stream_count > kWorkloadQueueMaxStreams ||
	    context.max_batch_size == 0 || context.max_batch_size > kWorkloadQueueMaxBatchSize ||
	    !workload_io_valid(context.io))
	{
		return false;
	}
	const std::size_t buffer_count = workload_queue_buffer_count(context);
	if (buffer_count == 0 || buffer_count > kWorkloadQueueMaxBuffers)
	{
		return false;
	}
	std::vector<bool> seen(kWorkloadQueueMaxItems + 1u, false);
	for (const WorkloadQueueItem& item : context.items)
	{
		if (!workload_queue_item_valid(item, context) || seen[static_cast<std::size_t>(item.sequence)])
		{
			return false;
		}
		seen[static_cast<std::size_t>(item.sequence)] = true;
	}
	return true;
}

inline WorkloadQueueState workload_queue_rejection(WorkloadQueueDecision decision)
{
	WorkloadQueueState state;
	state.decision = decision;
	return state;
}

inline WorkloadQueueState schedule_workload_execution_queue(const WorkloadQueueContext& context)
{
	if (!workload_queue_context_valid(context))
	{
		return workload_queue_rejection(WorkloadQueueDecision::reject_invalid_context);
	}

	for (const WorkloadQueueItem& item : context.items)
	{
		if (!item.comparison.valid || item.comparison.workload != item.request.workload ||
		    item.comparison.program_digest == 0)
		{
			return workload_queue_rejection(WorkloadQueueDecision::reject_missing_correctness);
		}
		if (!item.comparison.match)
		{
			return workload_queue_rejection(WorkloadQueueDecision::reject_result_mismatch);
		}
		if (!item.estimate.valid ||
		    item.estimate.decision != WorkloadCostDecision::allow_offload ||
		    item.estimate.workload != item.request.workload ||
		    item.estimate.program_digest != item.comparison.program_digest ||
		    (item.estimate.backend != WorkloadBackendAdvice::prefer_cuda &&
		     item.estimate.backend != WorkloadBackendAdvice::prefer_cuda_batch))
		{
			return workload_queue_rejection(WorkloadQueueDecision::reject_not_eligible);
		}
	}

	WorkloadQueueState state;
	std::vector<bool> retained(kWorkloadQueueMaxBuffers + 1u, false);
	std::vector<std::uint64_t> open_batches(static_cast<std::size_t>(context.stream_count) + 1u, 0);
	std::vector<bool> used_streams(static_cast<std::size_t>(context.stream_count) + 1u, false);

	for (const WorkloadQueueItem& item : context.items)
	{
		std::uint64_t open_id = open_batches[static_cast<std::size_t>(item.stream)];
		WorkloadQueueBatch* open_batch = nullptr;
		for (WorkloadQueueBatch& batch : state.batches)
		{
			if (batch.id == open_id)
			{
				open_batch = &batch;
				break;
			}
		}
		if (open_batch == nullptr || open_batch->items.size() >= context.max_batch_size)
		{
			WorkloadQueueBatch batch;
			batch.id = static_cast<std::uint64_t>(state.batches.size()) + 1u;
			batch.stream = item.stream;
			state.batches.push_back(batch);
			open_batch = &state.batches.back();
			open_batches[static_cast<std::size_t>(item.stream)] = open_batch->id;
		}
		open_batch->items.push_back(item.sequence);
		used_streams[static_cast<std::size_t>(item.stream)] = true;
		if (!workload_queue_add(open_batch->work_units, item.plan.total_units,
		                        open_batch->work_units) ||
		    !workload_queue_add(state.work_units, item.plan.total_units, state.work_units))
		{
			return workload_queue_rejection(WorkloadQueueDecision::reject_capacity);
		}

		for (const std::uint64_t id : item.persistent_buffers)
		{
			if (retained[static_cast<std::size_t>(id)])
			{
				std::uint64_t bytes = 0;
				std::uint64_t units = 0;
				if (!workload_queue_buffer_bytes(context, id, bytes) ||
				    !workload_queue_ceil_div(bytes, kWorkloadQueueTransferBytesPerUnit, units) ||
				    !workload_queue_add(state.saved_transfer_units, units,
				                        state.saved_transfer_units))
				{
					return workload_queue_rejection(WorkloadQueueDecision::reject_capacity);
				}
				++state.reused_buffers;
			}
			else
			{
				retained[static_cast<std::size_t>(id)] = true;
				++state.persistent_buffers;
			}
		}
	}

	if (state.work_units > kWorkloadQueueMaxWorkUnits ||
	    state.saved_transfer_units > kWorkloadQueueMaxWorkUnits)
	{
		return workload_queue_rejection(WorkloadQueueDecision::reject_capacity);
	}

	state.valid = true;
	state.decision = WorkloadQueueDecision::accept_work;
	state.queued_items = static_cast<std::uint64_t>(context.items.size());
	state.submitted_items = state.queued_items;
	state.completions.assign(context.items.size(), WorkloadQueueCompletion::submitted);
	state.batch_count = static_cast<std::uint64_t>(state.batches.size());
	for (const bool used : used_streams)
	{
		if (used)
		{
			++state.stream_count;
		}
	}
	return state;
}

inline WorkloadQueueState advance_workload_queue_completion(const WorkloadQueueState& input,
                                                            std::uint64_t count)
{
	WorkloadQueueState state = input;
	if (!state.valid || count == 0 || count > state.submitted_items - state.completed_items)
	{
		return state;
	}
	for (WorkloadQueueCompletion& completion : state.completions)
	{
		if (count == 0)
		{
			break;
		}
		if (completion == WorkloadQueueCompletion::submitted)
		{
			completion = WorkloadQueueCompletion::completed;
			++state.completed_items;
			--count;
		}
	}
	return state;
}

inline std::string_view workload_queue_decision_name(WorkloadQueueDecision decision)
{
	switch (decision)
	{
	case WorkloadQueueDecision::reject_invalid_context:
		return "reject_invalid_context";
	case WorkloadQueueDecision::reject_missing_correctness:
		return "reject_missing_correctness";
	case WorkloadQueueDecision::reject_result_mismatch:
		return "reject_result_mismatch";
	case WorkloadQueueDecision::reject_not_eligible:
		return "reject_not_eligible";
	case WorkloadQueueDecision::reject_capacity:
		return "reject_capacity";
	case WorkloadQueueDecision::accept_work:
		return "accept_work";
	}
	return "unknown";
}

inline std::string_view workload_queue_completion_name(WorkloadQueueCompletion completion)
{
	switch (completion)
	{
	case WorkloadQueueCompletion::pending:
		return "pending";
	case WorkloadQueueCompletion::submitted:
		return "submitted";
	case WorkloadQueueCompletion::completed:
		return "completed";
	}
	return "unknown";
}

inline std::string workload_queue_json_escape(std::string_view value)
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

inline std::string to_workload_execution_queue_json(const WorkloadQueueState& state)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (state.valid ? "true" : "false")
	    << ",\"decision\":\"" << workload_queue_decision_name(state.decision)
	    << "\",\"counters\":{\"queued_items\":" << state.queued_items
	    << ",\"submitted_items\":" << state.submitted_items
	    << ",\"completed_items\":" << state.completed_items
	    << ",\"batch_count\":" << state.batch_count
	    << ",\"stream_count\":" << state.stream_count
	    << ",\"persistent_buffers\":" << state.persistent_buffers
	    << ",\"reused_buffers\":" << state.reused_buffers
	    << ",\"saved_transfer_units\":" << state.saved_transfer_units
	    << ",\"work_units\":" << state.work_units
	    << "},\"batches\":[";
	for (std::size_t i = 0; i < state.batches.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const WorkloadQueueBatch& batch = state.batches[i];
		out << "{\"id\":" << batch.id << ",\"stream\":" << batch.stream << ",\"items\":[";
		for (std::size_t j = 0; j < batch.items.size(); ++j)
		{
			if (j != 0)
			{
				out << ',';
			}
			out << batch.items[j];
		}
		out << "],\"work_units\":" << batch.work_units << '}';
	}
	out << "],\"completions\":[";
	for (std::size_t i = 0; i < state.completions.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << workload_queue_completion_name(state.completions[i]) << '"';
	}
	out << "]}";
	return out.str();
}

}
