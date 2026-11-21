#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cellforge {

inline constexpr std::size_t kGameProfileMaxProfiles = 32;
inline constexpr std::size_t kGameProfileMaxWorkloads = 64;
inline constexpr std::size_t kGameProfileMaxFlags = 32;
inline constexpr std::size_t kGameProfileMaxNameLength = 64;
inline constexpr std::uint64_t kGameProfileMaxBatchSize = 16;
inline constexpr std::int64_t kGameProfileMaxAdjustmentUnits = 1000000ll;

enum class GameProfileBackendAdvice : std::uint8_t
{
	prefer_cpu,
	prefer_cuda,
	prefer_cuda_batch,
};

enum class GameProfileRegistryDecision : std::uint8_t
{
	reject_invalid_input,
	reject_invalid_profile,
	reject_conflict,
	reject_capacity,
	accept_profile,
};

enum class GameProfileSelectionDecision : std::uint8_t
{
	reject_invalid_selection,
	unknown_profile,
	reject_unknown_workload,
	reject_unsafe_workload,
	select_cpu,
	select_cuda,
	select_cuda_batch,
};

struct GameProfileFlags
{
	bool allow_offload = false;
	bool allow_batching = false;
	bool require_correctness_match = true;
	bool preserve_fallback = true;
	bool disable_specialization = false;
};

struct GameProfileWorkload
{
	bool valid = false;
	std::string workload;
	std::uint64_t program_digest = 0;
	GameProfileBackendAdvice backend = GameProfileBackendAdvice::prefer_cpu;
	std::uint64_t batch_size = 0;
	std::int64_t cost_adjustment_units = 0;
	bool safe = false;
};

struct GameProfile
{
	bool valid = false;
	std::string title_id;
	std::string name;
	std::string version;
	GameProfileFlags flags;
	std::vector<GameProfileWorkload> workloads;
	std::vector<std::string> compatibility_flags;
};

struct GameProfileRegistryState
{
	bool valid = false;
	GameProfileRegistryDecision decision = GameProfileRegistryDecision::reject_invalid_input;
	std::size_t capacity = 0;
	std::vector<GameProfile> profiles;
	std::uint64_t adds = 0;
	std::uint64_t workloads = 0;
};

struct GameProfileSelection
{
	bool valid = false;
	GameProfileSelectionDecision decision = GameProfileSelectionDecision::reject_invalid_selection;
	std::string title_id;
	std::string workload;
	GameProfileBackendAdvice backend = GameProfileBackendAdvice::prefer_cpu;
	std::uint64_t batch_size = 0;
	std::int64_t cost_adjustment_units = 0;
};

inline bool operator==(const GameProfileWorkload& lhs, const GameProfileWorkload& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest && lhs.backend == rhs.backend &&
	       lhs.batch_size == rhs.batch_size &&
	       lhs.cost_adjustment_units == rhs.cost_adjustment_units && lhs.safe == rhs.safe;
}

inline bool operator==(const GameProfile& lhs, const GameProfile& rhs)
{
	return lhs.valid == rhs.valid && lhs.title_id == rhs.title_id && lhs.name == rhs.name &&
	       lhs.version == rhs.version && lhs.flags.allow_offload == rhs.flags.allow_offload &&
	       lhs.flags.allow_batching == rhs.flags.allow_batching &&
	       lhs.flags.require_correctness_match == rhs.flags.require_correctness_match &&
	       lhs.flags.preserve_fallback == rhs.flags.preserve_fallback &&
	       lhs.flags.disable_specialization == rhs.flags.disable_specialization &&
	       lhs.workloads == rhs.workloads && lhs.compatibility_flags == rhs.compatibility_flags;
}

inline bool operator==(const GameProfileRegistryState& lhs, const GameProfileRegistryState& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.capacity == rhs.capacity && lhs.profiles == rhs.profiles && lhs.adds == rhs.adds &&
	       lhs.workloads == rhs.workloads;
}

inline bool operator==(const GameProfileSelection& lhs, const GameProfileSelection& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.title_id == rhs.title_id && lhs.workload == rhs.workload &&
	       lhs.backend == rhs.backend && lhs.batch_size == rhs.batch_size &&
	       lhs.cost_adjustment_units == rhs.cost_adjustment_units;
}

inline bool game_profile_name_valid(const std::string& value)
{
	return !value.empty() && value.size() <= kGameProfileMaxNameLength;
}

inline bool game_profile_flags_valid(const GameProfileFlags& flags)
{
	return flags.require_correctness_match && flags.preserve_fallback;
}

inline bool game_profile_backend_valid(GameProfileBackendAdvice backend)
{
	return backend == GameProfileBackendAdvice::prefer_cpu ||
	       backend == GameProfileBackendAdvice::prefer_cuda ||
	       backend == GameProfileBackendAdvice::prefer_cuda_batch;
}

inline bool game_profile_adjustment_valid(std::int64_t adjustment)
{
	return adjustment >= -kGameProfileMaxAdjustmentUnits &&
	       adjustment <= kGameProfileMaxAdjustmentUnits;
}

inline bool game_profile_workload_valid(const GameProfileWorkload& workload)
{
	return workload.valid && game_profile_name_valid(workload.workload) &&
	       workload.program_digest != 0 && game_profile_backend_valid(workload.backend) &&
	       workload.batch_size <= kGameProfileMaxBatchSize &&
	       game_profile_adjustment_valid(workload.cost_adjustment_units) && workload.safe;
}

inline GameProfileWorkload make_game_profile_workload(
    std::string workload, std::uint64_t program_digest, GameProfileBackendAdvice backend,
    std::uint64_t batch_size, std::int64_t cost_adjustment_units, bool safe)
{
	GameProfileWorkload entry;
	entry.workload = std::move(workload);
	entry.program_digest = program_digest;
	entry.backend = backend;
	entry.batch_size = batch_size;
	entry.cost_adjustment_units = cost_adjustment_units;
	entry.safe = safe;
	entry.valid = true;
	entry.valid = game_profile_workload_valid(entry);
	return entry;
}

inline bool game_profile_valid(const GameProfile& profile)
{
	if (!profile.valid || !game_profile_name_valid(profile.title_id) ||
	    !game_profile_name_valid(profile.name) || !game_profile_name_valid(profile.version) ||
	    !game_profile_flags_valid(profile.flags) || profile.workloads.empty() ||
	    profile.workloads.size() > kGameProfileMaxWorkloads ||
	    profile.compatibility_flags.size() > kGameProfileMaxFlags)
	{
		return false;
	}
	for (const GameProfileWorkload& workload : profile.workloads)
	{
		if (!game_profile_workload_valid(workload))
		{
			return false;
		}
	}
	for (const std::string& flag : profile.compatibility_flags)
	{
		if (!game_profile_name_valid(flag))
		{
			return false;
		}
	}
	for (std::size_t i = 0; i < profile.workloads.size(); ++i)
	{
		for (std::size_t j = i + 1u; j < profile.workloads.size(); ++j)
		{
			if (profile.workloads[i].workload == profile.workloads[j].workload &&
			    profile.workloads[i].program_digest == profile.workloads[j].program_digest)
			{
				return false;
			}
		}
	}
	return true;
}

inline GameProfile make_game_profile(std::string title_id, std::string name, std::string version,
                                     GameProfileFlags flags,
                                     const std::vector<GameProfileWorkload>& workloads,
                                     const std::vector<std::string>& compatibility_flags)
{
	GameProfile profile;
	profile.title_id = std::move(title_id);
	profile.name = std::move(name);
	profile.version = std::move(version);
	profile.flags = flags;
	profile.workloads = workloads;
	profile.compatibility_flags = compatibility_flags;
	profile.valid = true;
	profile.valid = game_profile_valid(profile);
	return profile;
}

inline GameProfileRegistryState game_profile_rejection(GameProfileRegistryDecision decision)
{
	GameProfileRegistryState state;
	state.decision = decision;
	return state;
}

inline std::size_t find_game_profile(const GameProfileRegistryState& state,
                                     const std::string& title_id, const std::string& version)
{
	for (std::size_t i = 0; i < state.profiles.size(); ++i)
	{
		if (state.profiles[i].title_id == title_id && state.profiles[i].version == version)
		{
			return i;
		}
	}
	return state.profiles.size();
}

inline GameProfileRegistryState add_game_profile(const GameProfileRegistryState& input,
                                                 const GameProfile& profile, std::size_t capacity)
{
	if (capacity == 0 || capacity > kGameProfileMaxProfiles)
	{
		return game_profile_rejection(GameProfileRegistryDecision::reject_capacity);
	}
	if (!game_profile_valid(profile) || (input.valid && input.capacity != capacity))
	{
		return game_profile_rejection(GameProfileRegistryDecision::reject_invalid_input);
	}
	if (find_game_profile(input, profile.title_id, profile.version) < input.profiles.size())
	{
		return game_profile_rejection(GameProfileRegistryDecision::reject_conflict);
	}
	if (input.profiles.size() >= capacity ||
	    input.workloads > std::numeric_limits<std::uint64_t>::max() - profile.workloads.size())
	{
		return game_profile_rejection(GameProfileRegistryDecision::reject_capacity);
	}

	GameProfileRegistryState state = input;
	state.valid = true;
	state.decision = GameProfileRegistryDecision::accept_profile;
	state.capacity = capacity;
	state.profiles.push_back(profile);
	++state.adds;
	state.workloads += static_cast<std::uint64_t>(profile.workloads.size());
	return state;
}

inline std::size_t find_game_profile_workload(const GameProfile& profile,
                                              const std::string& workload,
                                              std::uint64_t program_digest)
{
	for (std::size_t i = 0; i < profile.workloads.size(); ++i)
	{
		if (profile.workloads[i].workload == workload &&
		    profile.workloads[i].program_digest == program_digest)
		{
			return i;
		}
	}
	return profile.workloads.size();
}

inline GameProfileSelection game_profile_rejection(
    GameProfileSelectionDecision decision, const std::string& title_id,
    const std::string& workload)
{
	GameProfileSelection selection;
	selection.decision = decision;
	selection.title_id = title_id;
	selection.workload = workload;
	return selection;
}

inline GameProfileSelection select_game_profile_backend(
    const GameProfileRegistryState& state, const std::string& title_id,
    const std::string& version, const std::string& workload, std::uint64_t program_digest)
{
	if (!state.valid || !game_profile_name_valid(title_id) || !game_profile_name_valid(version) ||
	    !game_profile_name_valid(workload) || program_digest == 0)
	{
		return game_profile_rejection(GameProfileSelectionDecision::reject_invalid_selection,
		                              title_id, workload);
	}
	const std::size_t profile_index = find_game_profile(state, title_id, version);
	if (profile_index >= state.profiles.size())
	{
		return game_profile_rejection(GameProfileSelectionDecision::unknown_profile, title_id,
		                              workload);
	}
	const GameProfile& profile = state.profiles[profile_index];
	const std::size_t workload_index =
	    find_game_profile_workload(profile, workload, program_digest);
	if (workload_index >= profile.workloads.size())
	{
		return game_profile_rejection(GameProfileSelectionDecision::reject_unknown_workload,
		                              title_id, workload);
	}
	const GameProfileWorkload& entry = profile.workloads[workload_index];
	if (!entry.safe || !profile.flags.allow_offload)
	{
		return game_profile_rejection(GameProfileSelectionDecision::reject_unsafe_workload,
		                              title_id, workload);
	}

	GameProfileSelection selection;
	selection.valid = true;
	selection.title_id = title_id;
	selection.workload = workload;
	selection.cost_adjustment_units = entry.cost_adjustment_units;
	if (entry.backend == GameProfileBackendAdvice::prefer_cuda_batch &&
	    profile.flags.allow_batching && entry.batch_size != 0)
	{
		selection.decision = GameProfileSelectionDecision::select_cuda_batch;
		selection.backend = GameProfileBackendAdvice::prefer_cuda_batch;
		selection.batch_size = entry.batch_size;
		return selection;
	}
	if (entry.backend == GameProfileBackendAdvice::prefer_cuda ||
	    entry.backend == GameProfileBackendAdvice::prefer_cuda_batch)
	{
		selection.decision = GameProfileSelectionDecision::select_cuda;
		selection.backend = GameProfileBackendAdvice::prefer_cuda;
		return selection;
	}
	selection.decision = GameProfileSelectionDecision::select_cpu;
	selection.backend = GameProfileBackendAdvice::prefer_cpu;
	return selection;
}

inline std::string_view game_profile_registry_decision_name(GameProfileRegistryDecision decision)
{
	switch (decision)
	{
	case GameProfileRegistryDecision::reject_invalid_input:
		return "reject_invalid_input";
	case GameProfileRegistryDecision::reject_invalid_profile:
		return "reject_invalid_profile";
	case GameProfileRegistryDecision::reject_conflict:
		return "reject_conflict";
	case GameProfileRegistryDecision::reject_capacity:
		return "reject_capacity";
	case GameProfileRegistryDecision::accept_profile:
		return "accept_profile";
	}
	return "unknown";
}

inline std::string_view game_profile_selection_decision_name(GameProfileSelectionDecision decision)
{
	switch (decision)
	{
	case GameProfileSelectionDecision::reject_invalid_selection:
		return "reject_invalid_selection";
	case GameProfileSelectionDecision::unknown_profile:
		return "unknown_profile";
	case GameProfileSelectionDecision::reject_unknown_workload:
		return "reject_unknown_workload";
	case GameProfileSelectionDecision::reject_unsafe_workload:
		return "reject_unsafe_workload";
	case GameProfileSelectionDecision::select_cpu:
		return "select_cpu";
	case GameProfileSelectionDecision::select_cuda:
		return "select_cuda";
	case GameProfileSelectionDecision::select_cuda_batch:
		return "select_cuda_batch";
	}
	return "unknown";
}

inline std::string_view game_profile_backend_name(GameProfileBackendAdvice backend)
{
	switch (backend)
	{
	case GameProfileBackendAdvice::prefer_cpu:
		return "prefer_cpu";
	case GameProfileBackendAdvice::prefer_cuda:
		return "prefer_cuda";
	case GameProfileBackendAdvice::prefer_cuda_batch:
		return "prefer_cuda_batch";
	}
	return "unknown";
}

inline std::string game_profile_json_escape(std::string_view value)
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

inline std::string to_game_profile_registry_json(const GameProfileRegistryState& state)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (state.valid ? "true" : "false")
	    << ",\"decision\":\"" << game_profile_registry_decision_name(state.decision)
	    << "\",\"capacity\":" << state.capacity << ",\"counters\":{\"adds\":" << state.adds
	    << ",\"workloads\":" << state.workloads << "},\"profiles\":[";
	for (std::size_t i = 0; i < state.profiles.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const GameProfile& profile = state.profiles[i];
		out << "{\"title_id\":\"" << game_profile_json_escape(profile.title_id)
		    << "\",\"name\":\"" << game_profile_json_escape(profile.name)
		    << "\",\"version\":\"" << game_profile_json_escape(profile.version)
		    << "\",\"flags\":{\"allow_offload\":" << (profile.flags.allow_offload ? "true" : "false")
		    << ",\"allow_batching\":" << (profile.flags.allow_batching ? "true" : "false")
		    << ",\"require_correctness_match\":"
		    << (profile.flags.require_correctness_match ? "true" : "false")
		    << ",\"preserve_fallback\":"
		    << (profile.flags.preserve_fallback ? "true" : "false")
		    << ",\"disable_specialization\":"
		    << (profile.flags.disable_specialization ? "true" : "false")
		    << "},\"workloads\":[";
		for (std::size_t j = 0; j < profile.workloads.size(); ++j)
		{
			if (j != 0)
			{
				out << ',';
			}
			const GameProfileWorkload& workload = profile.workloads[j];
			out << "{\"workload\":\"" << game_profile_json_escape(workload.workload)
			    << "\",\"program_digest\":" << workload.program_digest << ",\"backend\":\""
			    << game_profile_backend_name(workload.backend)
			    << "\",\"batch_size\":" << workload.batch_size
			    << ",\"cost_adjustment_units\":" << workload.cost_adjustment_units
			    << ",\"safe\":" << (workload.safe ? "true" : "false") << '}';
		}
		out << "],\"compatibility_flags\":[";
		for (std::size_t j = 0; j < profile.compatibility_flags.size(); ++j)
		{
			if (j != 0)
			{
				out << ',';
			}
			out << '"' << game_profile_json_escape(profile.compatibility_flags[j]) << '"';
		}
		out << "]}";
	}
	out << "]}";
	return out.str();
}

}
