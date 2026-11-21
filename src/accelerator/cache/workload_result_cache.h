#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../cost/predicted_workload_cost.h"

namespace cellforge {

inline constexpr std::size_t kWorkloadResultCacheMaxEntries = 64;
inline constexpr std::size_t kWorkloadResultCacheMaxNameLength = 64;
inline constexpr std::uint64_t kWorkloadResultCacheMaxUnits = 1000000000ull;
inline constexpr std::uint64_t kWorkloadResultCacheMaxSamples = 4096ull;

enum class WorkloadResultCacheDecision : std::uint8_t
{
	reject_invalid_input,
	reject_invalid_capacity,
	cache_write,
};

struct WorkloadHardwareConfig
{
	bool valid = false;
	std::string name;
	std::string backend;
	std::string driver;
	std::uint32_t compute_major = 0;
	std::uint32_t compute_minor = 0;
	std::uint64_t memory_mb = 0;
	std::uint64_t bus_width = 0;
	std::uint64_t vector_width = 0;
	std::uint64_t hash = 0;
};

struct WorkloadResultCacheKey
{
	std::uint64_t workload_hash = 0;
	std::uint64_t program_digest = 0;
	std::uint64_t profile_digest = 0;
	std::uint64_t comparison_digest = 0;
	std::uint64_t hardware_hash = 0;
	std::uint64_t input_digest = 0;
	std::uint64_t output_digest = 0;
	std::uint64_t hash = 0;
};

struct WorkloadResultCacheRecord
{
	bool valid = false;
	WorkloadResultCacheKey key;
	std::string workload;
	std::string best_backend;
	std::uint64_t cpu_cost_units = 0;
	std::uint64_t offload_cost_units = 0;
	std::uint64_t batch_cost_units = 0;
	std::uint64_t transfer_units = 0;
	std::uint64_t synchronization_units = 0;
	std::uint64_t result_digest = 0;
	std::uint64_t sample_count = 0;
};

struct WorkloadResultCacheEntry
{
	WorkloadResultCacheRecord record;
	std::uint64_t last_sequence = 0;
	std::uint64_t use_count = 0;
};

struct WorkloadResultCacheState
{
	bool valid = false;
	WorkloadResultCacheDecision decision = WorkloadResultCacheDecision::reject_invalid_input;
	std::size_t capacity = 0;
	std::vector<WorkloadResultCacheEntry> entries;
	std::uint64_t operation = 0;
	std::uint64_t writes = 0;
	std::uint64_t hits = 0;
	std::uint64_t misses = 0;
	std::uint64_t inserts = 0;
	std::uint64_t updates = 0;
	std::uint64_t evictions = 0;
};

inline bool operator==(const WorkloadHardwareConfig& lhs, const WorkloadHardwareConfig& rhs)
{
	return lhs.valid == rhs.valid && lhs.name == rhs.name && lhs.backend == rhs.backend &&
	       lhs.driver == rhs.driver && lhs.compute_major == rhs.compute_major &&
	       lhs.compute_minor == rhs.compute_minor && lhs.memory_mb == rhs.memory_mb &&
	       lhs.bus_width == rhs.bus_width && lhs.vector_width == rhs.vector_width &&
	       lhs.hash == rhs.hash;
}

inline bool operator==(const WorkloadResultCacheKey& lhs, const WorkloadResultCacheKey& rhs)
{
	return lhs.workload_hash == rhs.workload_hash &&
	       lhs.program_digest == rhs.program_digest &&
	       lhs.profile_digest == rhs.profile_digest &&
	       lhs.comparison_digest == rhs.comparison_digest &&
	       lhs.hardware_hash == rhs.hardware_hash && lhs.input_digest == rhs.input_digest &&
	       lhs.output_digest == rhs.output_digest && lhs.hash == rhs.hash;
}

inline bool operator==(const WorkloadResultCacheRecord& lhs, const WorkloadResultCacheRecord& rhs)
{
	return lhs.valid == rhs.valid && lhs.key == rhs.key && lhs.workload == rhs.workload &&
	       lhs.best_backend == rhs.best_backend && lhs.cpu_cost_units == rhs.cpu_cost_units &&
	       lhs.offload_cost_units == rhs.offload_cost_units &&
	       lhs.batch_cost_units == rhs.batch_cost_units &&
	       lhs.transfer_units == rhs.transfer_units &&
	       lhs.synchronization_units == rhs.synchronization_units &&
	       lhs.result_digest == rhs.result_digest && lhs.sample_count == rhs.sample_count;
}

inline bool operator==(const WorkloadResultCacheEntry& lhs, const WorkloadResultCacheEntry& rhs)
{
	return lhs.record == rhs.record && lhs.last_sequence == rhs.last_sequence &&
	       lhs.use_count == rhs.use_count;
}

inline bool operator==(const WorkloadResultCacheState& lhs, const WorkloadResultCacheState& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.capacity == rhs.capacity && lhs.entries == rhs.entries &&
	       lhs.operation == rhs.operation && lhs.writes == rhs.writes && lhs.hits == rhs.hits &&
	       lhs.misses == rhs.misses && lhs.inserts == rhs.inserts && lhs.updates == rhs.updates &&
	       lhs.evictions == rhs.evictions;
}

inline std::uint64_t workload_result_cache_hash_string(std::string_view value)
{
	std::uint64_t hash = 1469598103934665603ull;
	for (const unsigned char ch : value)
	{
		hash ^= static_cast<std::uint64_t>(ch);
		hash *= 1099511628211ull;
	}
	return hash;
}

inline std::uint64_t workload_result_cache_mix(std::uint64_t hash, std::uint64_t value)
{
	hash ^= value + 1442695040888963407ull;
	hash *= 1099511628211ull;
	hash ^= hash >> 29;
	return hash;
}

inline bool workload_result_cache_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kWorkloadResultCacheMaxNameLength;
}

inline bool workload_hardware_config_valid(const WorkloadHardwareConfig& config)
{
	return config.valid && workload_result_cache_name_valid(config.name) &&
	       workload_result_cache_name_valid(config.backend) &&
	       workload_result_cache_name_valid(config.driver) && config.compute_major <= 99 &&
	       config.compute_minor <= 99 && config.memory_mb <= 1048576ull &&
	       config.bus_width <= 65536ull && config.vector_width != 0 &&
	       config.vector_width <= 1024ull && config.hash != 0;
}

inline WorkloadHardwareConfig make_workload_hardware_config(
    std::string name, std::string backend, std::string driver, std::uint32_t compute_major,
    std::uint32_t compute_minor, std::uint64_t memory_mb, std::uint64_t bus_width,
    std::uint64_t vector_width)
{
	WorkloadHardwareConfig config;
	config.name = std::move(name);
	config.backend = std::move(backend);
	config.driver = std::move(driver);
	config.compute_major = compute_major;
	config.compute_minor = compute_minor;
	config.memory_mb = memory_mb;
	config.bus_width = bus_width;
	config.vector_width = vector_width;
	std::uint64_t hash = workload_result_cache_hash_string(config.name);
	hash = workload_result_cache_mix(hash, workload_result_cache_hash_string(config.backend));
	hash = workload_result_cache_mix(hash, workload_result_cache_hash_string(config.driver));
	hash = workload_result_cache_mix(hash, config.compute_major);
	hash = workload_result_cache_mix(hash, config.compute_minor);
	hash = workload_result_cache_mix(hash, config.memory_mb);
	hash = workload_result_cache_mix(hash, config.bus_width);
	hash = workload_result_cache_mix(hash, config.vector_width);
	config.hash = hash;
	config.valid = true;
	config.valid = workload_hardware_config_valid(config);
	return config;
}

inline bool workload_result_cache_key_valid(const WorkloadResultCacheKey& key)
{
	return key.workload_hash != 0 && key.program_digest != 0 && key.profile_digest != 0 &&
	       key.comparison_digest != 0 && key.hardware_hash != 0 && key.input_digest != 0 &&
	       key.output_digest != 0 && key.hash != 0;
}

inline WorkloadResultCacheKey make_workload_result_cache_key(
    std::string_view workload, std::uint64_t program_digest, std::uint64_t profile_digest,
    std::uint64_t comparison_digest, const WorkloadHardwareConfig& hardware,
    std::uint64_t input_digest, std::uint64_t output_digest)
{
	WorkloadResultCacheKey key;
	key.workload_hash = workload_result_cache_hash_string(workload);
	key.program_digest = program_digest;
	key.profile_digest = profile_digest;
	key.comparison_digest = comparison_digest;
	key.hardware_hash = hardware.hash;
	key.input_digest = input_digest;
	key.output_digest = output_digest;
	std::uint64_t hash = key.workload_hash;
	hash = workload_result_cache_mix(hash, program_digest);
	hash = workload_result_cache_mix(hash, profile_digest);
	hash = workload_result_cache_mix(hash, comparison_digest);
	hash = workload_result_cache_mix(hash, hardware.hash);
	hash = workload_result_cache_mix(hash, input_digest);
	hash = workload_result_cache_mix(hash, output_digest);
	key.hash = hash;
	return key;
}

inline std::string_view workload_result_cache_best_backend(std::uint64_t cpu_cost_units,
                                                           std::uint64_t offload_cost_units,
                                                           std::uint64_t batch_cost_units)
{
	if (cpu_cost_units <= offload_cost_units && cpu_cost_units <= batch_cost_units)
	{
		return "cpu_jit";
	}
	if (offload_cost_units <= batch_cost_units)
	{
		return "cuda";
	}
	return "cuda_batch";
}

inline bool workload_result_cache_record_valid(const WorkloadResultCacheRecord& record)
{
	if (!record.valid || !workload_result_cache_key_valid(record.key) ||
	    !workload_result_cache_name_valid(record.workload) ||
	    !workload_result_cache_name_valid(record.best_backend) ||
	    record.cpu_cost_units > kWorkloadResultCacheMaxUnits ||
	    record.offload_cost_units > kWorkloadResultCacheMaxUnits ||
	    record.batch_cost_units > kWorkloadResultCacheMaxUnits ||
	    record.transfer_units > kWorkloadResultCacheMaxUnits ||
	    record.synchronization_units > kWorkloadResultCacheMaxUnits ||
	    record.result_digest == 0 || record.sample_count == 0 ||
	    record.sample_count > kWorkloadResultCacheMaxSamples)
	{
		return false;
	}
	return record.best_backend == "cpu_jit" || record.best_backend == "cuda" ||
	       record.best_backend == "cuda_batch";
}

inline WorkloadResultCacheRecord make_workload_result_cache_record(
    const WorkloadResultCacheKey& key, std::string workload, std::uint64_t cpu_cost_units,
    std::uint64_t offload_cost_units, std::uint64_t batch_cost_units,
    std::uint64_t transfer_units, std::uint64_t synchronization_units,
    std::uint64_t result_digest, std::uint64_t sample_count)
{
	WorkloadResultCacheRecord record;
	record.key = key;
	record.workload = std::move(workload);
	record.cpu_cost_units = cpu_cost_units;
	record.offload_cost_units = offload_cost_units;
	record.batch_cost_units = batch_cost_units;
	record.transfer_units = transfer_units;
	record.synchronization_units = synchronization_units;
	record.result_digest = result_digest;
	record.sample_count = sample_count;
	record.best_backend = workload_result_cache_best_backend(cpu_cost_units, offload_cost_units,
	                                                         batch_cost_units);
	record.valid = true;
	record.valid = workload_result_cache_record_valid(record);
	return record;
}

inline WorkloadResultCacheRecord make_workload_result_cache_record(
    const WorkloadResultCacheKey& key, const WorkloadCostEstimate& estimate,
    std::uint64_t result_digest, std::uint64_t sample_count)
{
	return make_workload_result_cache_record(
	    key, estimate.workload, estimate.cpu_total_units, estimate.offload_total_units,
	    estimate.offload_total_units, estimate.offload_transfer_units,
	    estimate.offload_synchronization_units, result_digest, sample_count);
}

inline WorkloadResultCacheState workload_result_cache_rejection(
    WorkloadResultCacheDecision decision)
{
	WorkloadResultCacheState state;
	state.decision = decision;
	return state;
}

inline std::size_t workload_result_cache_find(const WorkloadResultCacheState& state,
                                              const WorkloadResultCacheKey& key)
{
	if (!workload_result_cache_key_valid(key))
	{
		return state.entries.size();
	}
	for (std::size_t i = 0; i < state.entries.size(); ++i)
	{
		if (state.entries[i].record.key == key)
		{
			return i;
		}
	}
	return state.entries.size();
}

inline std::size_t workload_result_cache_lru(const WorkloadResultCacheState& state)
{
	std::size_t victim = 0;
	for (std::size_t i = 1; i < state.entries.size(); ++i)
	{
		if (state.entries[i].last_sequence < state.entries[victim].last_sequence ||
		    (state.entries[i].last_sequence == state.entries[victim].last_sequence &&
		     state.entries[i].record.key.hash < state.entries[victim].record.key.hash))
		{
			victim = i;
		}
	}
	return victim;
}

inline WorkloadResultCacheState update_workload_result_cache(
    const WorkloadResultCacheState& input, const WorkloadResultCacheRecord& record,
    std::size_t capacity)
{
	if (capacity == 0 || capacity > kWorkloadResultCacheMaxEntries)
	{
		return workload_result_cache_rejection(WorkloadResultCacheDecision::reject_invalid_capacity);
	}
	if (!workload_result_cache_record_valid(record) ||
	    (input.valid && input.capacity != capacity))
	{
		return workload_result_cache_rejection(WorkloadResultCacheDecision::reject_invalid_input);
	}

	WorkloadResultCacheState state = input;
	state.valid = true;
	state.capacity = capacity;
	state.decision = WorkloadResultCacheDecision::cache_write;
	if (state.operation == std::numeric_limits<std::uint64_t>::max() ||
	    state.writes == std::numeric_limits<std::uint64_t>::max())
	{
		return workload_result_cache_rejection(WorkloadResultCacheDecision::reject_invalid_input);
	}
	const std::uint64_t sequence = ++state.operation;
	++state.writes;

	const std::size_t found = workload_result_cache_find(state, record.key);
	if (found < state.entries.size())
	{
		state.entries[found].record = record;
		state.entries[found].last_sequence = sequence;
		++state.entries[found].use_count;
		++state.hits;
		++state.updates;
		return state;
	}

	++state.misses;
	++state.inserts;
	if (state.entries.size() >= capacity)
	{
		const std::size_t victim = workload_result_cache_lru(state);
		state.entries.erase(state.entries.begin() +
		                    static_cast<std::vector<WorkloadResultCacheEntry>::difference_type>(victim));
		++state.evictions;
	}

	WorkloadResultCacheEntry entry;
	entry.record = record;
	entry.last_sequence = sequence;
	entry.use_count = 1u;
	state.entries.push_back(entry);
	return state;
}

inline std::string_view workload_result_cache_decision_name(WorkloadResultCacheDecision decision)
{
	switch (decision)
	{
	case WorkloadResultCacheDecision::reject_invalid_input:
		return "reject_invalid_input";
	case WorkloadResultCacheDecision::reject_invalid_capacity:
		return "reject_invalid_capacity";
	case WorkloadResultCacheDecision::cache_write:
		return "cache_write";
	}
	return "unknown";
}

inline std::string workload_result_cache_json_escape(std::string_view value)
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

inline std::string to_workload_result_cache_json(const WorkloadResultCacheState& state)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (state.valid ? "true" : "false")
	    << ",\"decision\":\"" << workload_result_cache_decision_name(state.decision)
	    << "\",\"capacity\":" << state.capacity << ",\"counters\":{\"writes\":" << state.writes
	    << ",\"hits\":" << state.hits << ",\"misses\":" << state.misses
	    << ",\"inserts\":" << state.inserts << ",\"updates\":" << state.updates
	    << ",\"evictions\":" << state.evictions << "},\"entries\":[";
	for (std::size_t i = 0; i < state.entries.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const WorkloadResultCacheEntry& entry = state.entries[i];
		const WorkloadResultCacheRecord& record = entry.record;
		out << "{\"workload\":\"" << workload_result_cache_json_escape(record.workload)
		    << "\",\"workload_hash\":" << record.key.workload_hash
		    << ",\"hardware_hash\":" << record.key.hardware_hash
		    << ",\"best_backend\":\"" << workload_result_cache_json_escape(record.best_backend)
		    << "\",\"cpu_cost_units\":" << record.cpu_cost_units
		    << ",\"offload_cost_units\":" << record.offload_cost_units
		    << ",\"batch_cost_units\":" << record.batch_cost_units
		    << ",\"transfer_units\":" << record.transfer_units
		    << ",\"synchronization_units\":" << record.synchronization_units
		    << ",\"result_digest\":" << record.result_digest
		    << ",\"sample_count\":" << record.sample_count
		    << ",\"last_sequence\":" << entry.last_sequence
		    << ",\"use_count\":" << entry.use_count << '}';
	}
	out << "]}";
	return out.str();
}

}
