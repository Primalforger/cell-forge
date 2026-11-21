#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "workload_execution_queue.h"

namespace cellforge {

inline constexpr std::size_t kWorkloadResidencyMaxBuffers = 64;
inline constexpr std::uint64_t kWorkloadResidencyMaxBufferBytes = 1073741824ull;
inline constexpr std::uint64_t kWorkloadResidencyMaxTotalBytes = 4294967296ull;

enum class WorkloadResidencyDecision : std::uint8_t
{
	reject_invalid_queue,
	reject_invalid_capacity,
	reject_invalid_buffer,
	reject_capacity,
	track_buffers,
};

struct WorkloadResidencyEntry
{
	std::uint64_t id = 0;
	std::uint64_t bytes = 0;
	std::uint64_t last_sequence = 0;
	std::uint64_t use_count = 0;
};

struct WorkloadResidencyStep
{
	std::uint64_t sequence = 0;
	std::uint64_t stream = 0;
	std::uint64_t requested_buffers = 0;
	std::uint64_t resident_buffers = 0;
	std::uint64_t transferred_buffers = 0;
	std::uint64_t retained_buffers = 0;
	std::uint64_t evicted_buffers = 0;
	std::uint64_t transferred_bytes = 0;
	std::uint64_t avoided_bytes = 0;
};

struct WorkloadResidencyState
{
	bool valid = false;
	WorkloadResidencyDecision decision = WorkloadResidencyDecision::reject_invalid_queue;
	std::size_t capacity = 0;
	std::vector<WorkloadResidencyEntry> entries;
	std::vector<WorkloadResidencyStep> steps;
	std::uint64_t tracked_items = 0;
	std::uint64_t transferred_buffers = 0;
	std::uint64_t retained_buffers = 0;
	std::uint64_t evicted_buffers = 0;
	std::uint64_t transferred_bytes = 0;
	std::uint64_t avoided_bytes = 0;
	std::uint64_t peak_resident_buffers = 0;
};

inline bool operator==(const WorkloadResidencyEntry& lhs, const WorkloadResidencyEntry& rhs)
{
	return lhs.id == rhs.id && lhs.bytes == rhs.bytes &&
	       lhs.last_sequence == rhs.last_sequence && lhs.use_count == rhs.use_count;
}

inline bool operator==(const WorkloadResidencyStep& lhs, const WorkloadResidencyStep& rhs)
{
	return lhs.sequence == rhs.sequence && lhs.stream == rhs.stream &&
	       lhs.requested_buffers == rhs.requested_buffers &&
	       lhs.resident_buffers == rhs.resident_buffers &&
	       lhs.transferred_buffers == rhs.transferred_buffers &&
	       lhs.retained_buffers == rhs.retained_buffers &&
	       lhs.evicted_buffers == rhs.evicted_buffers &&
	       lhs.transferred_bytes == rhs.transferred_bytes &&
	       lhs.avoided_bytes == rhs.avoided_bytes;
}

inline bool operator==(const WorkloadResidencyState& lhs, const WorkloadResidencyState& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.capacity == rhs.capacity && lhs.entries == rhs.entries &&
	       lhs.steps == rhs.steps && lhs.tracked_items == rhs.tracked_items &&
	       lhs.transferred_buffers == rhs.transferred_buffers &&
	       lhs.retained_buffers == rhs.retained_buffers &&
	       lhs.evicted_buffers == rhs.evicted_buffers &&
	       lhs.transferred_bytes == rhs.transferred_bytes &&
	       lhs.avoided_bytes == rhs.avoided_bytes &&
	       lhs.peak_resident_buffers == rhs.peak_resident_buffers;
}

inline WorkloadResidencyState workload_residency_rejection(WorkloadResidencyDecision decision)
{
	WorkloadResidencyState state;
	state.decision = decision;
	return state;
}

inline bool workload_residency_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& out)
{
	if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs)
	{
		return false;
	}
	out = lhs + rhs;
	return true;
}

inline std::size_t workload_residency_find(const std::vector<WorkloadResidencyEntry>& entries,
                                           std::uint64_t id)
{
	for (std::size_t i = 0; i < entries.size(); ++i)
	{
		if (entries[i].id == id)
		{
			return i;
		}
	}
	return entries.size();
}

inline std::size_t workload_residency_lru(const std::vector<WorkloadResidencyEntry>& entries)
{
	std::size_t victim = 0;
	for (std::size_t i = 1; i < entries.size(); ++i)
	{
		if (entries[i].last_sequence < entries[victim].last_sequence ||
		    (entries[i].last_sequence == entries[victim].last_sequence &&
		     entries[i].id < entries[victim].id))
		{
			victim = i;
		}
	}
	return victim;
}

inline WorkloadResidencyState track_workload_residency(const WorkloadQueueContext& context,
                                                        const WorkloadQueueState& queue,
                                                        std::size_t resident_capacity)
{
	if (!queue.valid || queue.decision != WorkloadQueueDecision::accept_work ||
	    !workload_queue_context_valid(context) ||
	    queue.queued_items != static_cast<std::uint64_t>(context.items.size()) ||
	    queue.submitted_items != queue.queued_items || queue.completions.size() != context.items.size())
	{
		return workload_residency_rejection(WorkloadResidencyDecision::reject_invalid_queue);
	}
	if (resident_capacity == 0 || resident_capacity > kWorkloadResidencyMaxBuffers)
	{
		return workload_residency_rejection(WorkloadResidencyDecision::reject_invalid_capacity);
	}

	WorkloadResidencyState state;
	state.capacity = resident_capacity;
	std::vector<WorkloadResidencyEntry> entries;
	for (const WorkloadQueueItem& item : context.items)
	{
		WorkloadResidencyStep step;
		step.sequence = item.sequence;
		step.stream = item.stream;
		step.requested_buffers = static_cast<std::uint64_t>(item.persistent_buffers.size());
		std::vector<bool> requested(kWorkloadResidencyMaxBuffers + 1u, false);

		for (const std::uint64_t id : item.persistent_buffers)
		{
			if (requested[static_cast<std::size_t>(id)])
			{
				continue;
			}
			requested[static_cast<std::size_t>(id)] = true;

			std::uint64_t bytes = 0;
			if (!workload_queue_buffer_bytes(context, id, bytes) ||
			    bytes > kWorkloadResidencyMaxBufferBytes)
			{
				return workload_residency_rejection(WorkloadResidencyDecision::reject_invalid_buffer);
			}

			const std::size_t found = workload_residency_find(entries, id);
			if (found < entries.size())
			{
				entries[found].last_sequence = item.sequence;
				++entries[found].use_count;
				++step.retained_buffers;
				if (!workload_residency_add(step.avoided_bytes, bytes, step.avoided_bytes) ||
				    !workload_residency_add(state.avoided_bytes, bytes, state.avoided_bytes) ||
				    state.avoided_bytes > kWorkloadResidencyMaxTotalBytes)
				{
					return workload_residency_rejection(WorkloadResidencyDecision::reject_capacity);
				}
				continue;
			}

			if (entries.size() >= resident_capacity)
			{
				const std::size_t victim = workload_residency_lru(entries);
				entries.erase(entries.begin() +
				              static_cast<std::vector<WorkloadResidencyEntry>::difference_type>(victim));
				++step.evicted_buffers;
				++state.evicted_buffers;
			}

			WorkloadResidencyEntry entry;
			entry.id = id;
			entry.bytes = bytes;
			entry.last_sequence = item.sequence;
			entry.use_count = 1u;
			entries.push_back(entry);
			++step.transferred_buffers;
			if (!workload_residency_add(step.transferred_bytes, bytes, step.transferred_bytes) ||
			    !workload_residency_add(state.transferred_bytes, bytes, state.transferred_bytes) ||
			    !workload_residency_add(state.transferred_buffers, 1u, state.transferred_buffers) ||
			    state.transferred_bytes > kWorkloadResidencyMaxTotalBytes)
			{
				return workload_residency_rejection(WorkloadResidencyDecision::reject_capacity);
			}
		}

		if (!workload_residency_add(state.retained_buffers, step.retained_buffers,
		                            state.retained_buffers) ||
		    !workload_residency_add(state.tracked_items, 1u, state.tracked_items))
		{
			return workload_residency_rejection(WorkloadResidencyDecision::reject_capacity);
		}
		step.resident_buffers = static_cast<std::uint64_t>(entries.size());
		if (step.resident_buffers > state.peak_resident_buffers)
		{
			state.peak_resident_buffers = step.resident_buffers;
		}
		state.steps.push_back(step);
	}

	state.entries = entries;
	state.valid = true;
	state.decision = WorkloadResidencyDecision::track_buffers;
	return state;
}

inline std::string_view workload_residency_decision_name(WorkloadResidencyDecision decision)
{
	switch (decision)
	{
	case WorkloadResidencyDecision::reject_invalid_queue:
		return "reject_invalid_queue";
	case WorkloadResidencyDecision::reject_invalid_capacity:
		return "reject_invalid_capacity";
	case WorkloadResidencyDecision::reject_invalid_buffer:
		return "reject_invalid_buffer";
	case WorkloadResidencyDecision::reject_capacity:
		return "reject_capacity";
	case WorkloadResidencyDecision::track_buffers:
		return "track_buffers";
	}
	return "unknown";
}

inline std::string to_workload_residency_json(const WorkloadResidencyState& state)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (state.valid ? "true" : "false")
	    << ",\"decision\":\"" << workload_residency_decision_name(state.decision)
	    << "\",\"capacity\":" << state.capacity << ",\"counters\":{\"tracked_items\":"
	    << state.tracked_items << ",\"transferred_buffers\":" << state.transferred_buffers
	    << ",\"retained_buffers\":" << state.retained_buffers
	    << ",\"evicted_buffers\":" << state.evicted_buffers
	    << ",\"transferred_bytes\":" << state.transferred_bytes
	    << ",\"avoided_bytes\":" << state.avoided_bytes
	    << ",\"peak_resident_buffers\":" << state.peak_resident_buffers
	    << "},\"resident\":[";
	for (std::size_t i = 0; i < state.entries.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const WorkloadResidencyEntry& entry = state.entries[i];
		out << "{\"id\":" << entry.id << ",\"bytes\":" << entry.bytes
		    << ",\"last_sequence\":" << entry.last_sequence
		    << ",\"use_count\":" << entry.use_count << '}';
	}
	out << "],\"steps\":[";
	for (std::size_t i = 0; i < state.steps.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const WorkloadResidencyStep& step = state.steps[i];
		out << "{\"sequence\":" << step.sequence << ",\"stream\":" << step.stream
		    << ",\"requested_buffers\":" << step.requested_buffers
		    << ",\"resident_buffers\":" << step.resident_buffers
		    << ",\"transferred_buffers\":" << step.transferred_buffers
		    << ",\"retained_buffers\":" << step.retained_buffers
		    << ",\"evicted_buffers\":" << step.evicted_buffers
		    << ",\"transferred_bytes\":" << step.transferred_bytes
		    << ",\"avoided_bytes\":" << step.avoided_bytes << '}';
	}
	out << "]}";
	return out.str();
}

}
