#include "../../src/accelerator/profile/game_profile.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kProfileProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kMatrixProgramDigest = 0xc2b2ae3d27d4eb4full;

GameProfileFlags make_flags(bool allow_offload = true, bool allow_batching = true)
{
	GameProfileFlags flags;
	flags.allow_offload = allow_offload;
	flags.allow_batching = allow_batching;
	flags.require_correctness_match = true;
	flags.preserve_fallback = true;
	return flags;
}

GameProfileWorkload make_workload(const std::string& workload, std::uint64_t digest,
                                  GameProfileBackendAdvice backend, std::uint64_t batch_size,
                                  std::int64_t adjustment = 0, bool safe = true)
{
	return make_game_profile_workload(workload, digest, backend, batch_size, adjustment, safe);
}

GameProfile make_profile(const GameProfileFlags& flags = make_flags())
{
	const std::vector<GameProfileWorkload> workloads = {
	    make_workload("synthetic.data_parallel", kProfileProgramDigest,
	                  GameProfileBackendAdvice::prefer_cuda, 1u, -5),
	    make_workload("synthetic.matrix", kMatrixProgramDigest,
	                  GameProfileBackendAdvice::prefer_cuda_batch, 4u, -10),
	};
	return make_game_profile("NPXS00001", "Synthetic Profile", "1", flags, workloads,
	                         {"safe-kernels", "batch-known"});
}

}

TEST(GameProfile, ValidatesAndStoresProfiles)
{
	const GameProfile profile = make_profile();
	const GameProfileRegistryState state = add_game_profile({}, profile, 2u);

	EXPECT_TRUE(game_profile_valid(profile));
	EXPECT_TRUE(state.valid);
	EXPECT_EQ(state.decision, GameProfileRegistryDecision::accept_profile);
	EXPECT_EQ(state.capacity, 2u);
	EXPECT_EQ(state.adds, 1u);
	EXPECT_EQ(state.workloads, 2u);
	ASSERT_EQ(state.profiles.size(), 1u);
	EXPECT_EQ(state.profiles[0], profile);
	EXPECT_EQ(find_game_profile(state, "NPXS00001", "1"), 0u);
}

TEST(GameProfile, SelectsBatchBackendAndAdjustments)
{
	const GameProfileRegistryState state = add_game_profile({}, make_profile(), 2u);
	const GameProfileSelection batch = select_game_profile_backend(
	    state, "NPXS00001", "1", "synthetic.matrix", kMatrixProgramDigest);
	const GameProfileSelection single = select_game_profile_backend(
	    state, "NPXS00001", "1", "synthetic.data_parallel", kProfileProgramDigest);

	EXPECT_TRUE(batch.valid);
	EXPECT_EQ(batch.decision, GameProfileSelectionDecision::select_cuda_batch);
	EXPECT_EQ(batch.backend, GameProfileBackendAdvice::prefer_cuda_batch);
	EXPECT_EQ(batch.batch_size, 4u);
	EXPECT_EQ(batch.cost_adjustment_units, -10);
	EXPECT_EQ(batch.title_id, "NPXS00001");
	EXPECT_TRUE(single.valid);
	EXPECT_EQ(single.decision, GameProfileSelectionDecision::select_cuda);
	EXPECT_EQ(single.backend, GameProfileBackendAdvice::prefer_cuda);
	EXPECT_EQ(single.batch_size, 0u);
	EXPECT_EQ(single.cost_adjustment_units, -5);
}

TEST(GameProfile, FallsBackForDisabledOffloadUnknownAndUnsafeEntries)
{
	const GameProfileRegistryState offload_disabled =
	    add_game_profile({}, make_profile(make_flags(false, true)), 2u);
	const GameProfileRegistryState batching_disabled =
	    add_game_profile({}, make_profile(make_flags(true, false)), 2u);
	const GameProfileRegistryState state = add_game_profile({}, make_profile(), 2u);

	EXPECT_EQ(select_game_profile_backend(offload_disabled, "NPXS00001", "1", "synthetic.matrix",
	                                       kMatrixProgramDigest)
	              .decision,
	          GameProfileSelectionDecision::reject_unsafe_workload);
	EXPECT_EQ(select_game_profile_backend(batching_disabled, "NPXS00001", "1", "synthetic.matrix",
	                                       kMatrixProgramDigest)
	              .decision,
	          GameProfileSelectionDecision::select_cuda);
	EXPECT_EQ(select_game_profile_backend(state, "NPXS99999", "1", "synthetic.matrix",
	                                       kMatrixProgramDigest)
	              .decision,
	          GameProfileSelectionDecision::unknown_profile);
	EXPECT_EQ(select_game_profile_backend(state, "NPXS00001", "1", "synthetic.unknown", 0x1234ull)
	              .decision,
	          GameProfileSelectionDecision::reject_unknown_workload);
}

TEST(GameProfile, RejectsInvalidConflictingAndOverflowProfiles)
{
	const GameProfile profile = make_profile();
	GameProfileFlags invalid_flags = make_flags();
	invalid_flags.preserve_fallback = false;
	const GameProfile invalid_profile = make_profile(invalid_flags);
	const GameProfileRegistryState state = add_game_profile({}, profile, 2u);
	const GameProfileRegistryState single_capacity_state = add_game_profile({}, profile, 1u);

	EXPECT_FALSE(game_profile_workload_valid(
	    make_workload("synthetic.data_parallel", 0ull, GameProfileBackendAdvice::prefer_cuda, 1u)));
	EXPECT_FALSE(game_profile_valid(invalid_profile));
	EXPECT_EQ(add_game_profile({}, invalid_profile, 2u).decision,
	          GameProfileRegistryDecision::reject_invalid_input);
	EXPECT_EQ(add_game_profile({}, profile, 0u).decision,
	          GameProfileRegistryDecision::reject_capacity);
	EXPECT_EQ(add_game_profile(state, profile, 2u).decision,
	          GameProfileRegistryDecision::reject_conflict);
	const GameProfile second = make_game_profile(
	    "NPXS00002", "Second Profile", "1", make_flags(), {make_workload(
	        "synthetic.data_parallel", kProfileProgramDigest, GameProfileBackendAdvice::prefer_cpu,
	        0u)}, {});
	EXPECT_EQ(add_game_profile(single_capacity_state, second, 1u).decision,
	          GameProfileRegistryDecision::reject_capacity);
}

TEST(GameProfile, JsonIsStableAndTimingFree)
{
	const GameProfileRegistryState state = add_game_profile({}, make_profile(), 2u);
	const std::string json = to_game_profile_registry_json(state);
	EXPECT_EQ(json, to_game_profile_registry_json(state));

	const std::vector<const char*> expected = {
	    "\"title_id\":\"NPXS00001\"", "\"allow_offload\":true", "\"allow_batching\":true",
	    "\"batch_size\":4",           "\"cost_adjustment_units\":-10", "\"safe\":true",
	    "\"adds\":1",                 "\"workloads\":2"};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}
	const std::vector<const char*> forbidden = {"gpu",     "time",  "clock",  "chrono",
	                                             "latency", "speedup", "fps", "hz", "utilization",
	                                             "wall"};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
