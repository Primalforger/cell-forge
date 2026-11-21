#include "../../src/accelerator/cache/workload_result_cache.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kCacheProgramDigest = 0x9e3779b97f4a7c15ull;
constexpr std::uint64_t kCacheProfileDigest = 0x85ebca6bc2b2c95aull;
constexpr std::uint64_t kCacheComparisonDigest = 0xc2b2ae3d27d4eb4full;

WorkloadHardwareConfig make_hardware(const std::string& driver = "driver-1")
{
	return make_workload_hardware_config("generic-offload", "cuda", driver, 8u, 9u, 16384u, 256u,
	                                     4u);
}

WorkloadResultCacheKey make_key(const WorkloadHardwareConfig& hardware,
                                std::uint64_t input_digest = 0x1111111111111111ull)
{
	return make_workload_result_cache_key("synthetic.data_parallel", kCacheProgramDigest,
	                                      kCacheProfileDigest, kCacheComparisonDigest, hardware,
	                                      input_digest, 0x2222222222222222ull);
}

WorkloadResultCacheRecord make_record(const WorkloadResultCacheKey& key, std::uint64_t cpu_units,
                                      std::uint64_t offload_units, std::uint64_t batch_units,
                                      std::uint64_t sample_count = 1u)
{
	return make_workload_result_cache_record(key, "synthetic.data_parallel", cpu_units,
	                                         offload_units, batch_units, 24u, 6u,
	                                         0x3333333333333333ull, sample_count);
}

}

TEST(WorkloadResultCache, HashesWorkloadAndHardwareIdentity)
{
	const WorkloadHardwareConfig hardware = make_hardware();
	const WorkloadHardwareConfig same_hardware = make_hardware();
	const WorkloadHardwareConfig other_hardware = make_hardware("driver-2");
	const WorkloadResultCacheKey key = make_key(hardware);
	const WorkloadResultCacheKey same_key = make_key(same_hardware);
	const WorkloadResultCacheKey other_key = make_key(other_hardware);

	EXPECT_TRUE(workload_hardware_config_valid(hardware));
	EXPECT_EQ(hardware, same_hardware);
	EXPECT_EQ(hardware.hash, same_hardware.hash);
	EXPECT_NE(hardware.hash, other_hardware.hash);
	EXPECT_TRUE(workload_result_cache_key_valid(key));
	EXPECT_EQ(key, same_key);
	EXPECT_EQ(key.hash, same_key.hash);
	EXPECT_NE(key.hash, other_key.hash);
}

TEST(WorkloadResultCache, InsertsAndUpdatesRecordsByKey)
{
	const WorkloadResultCacheKey key = make_key(make_hardware());
	const WorkloadResultCacheState inserted =
	    update_workload_result_cache({}, make_record(key, 100u, 80u, 90u), 2u);
	const WorkloadResultCacheState updated =
	    update_workload_result_cache(inserted, make_record(key, 100u, 70u, 60u, 2u), 2u);

	EXPECT_TRUE(inserted.valid);
	EXPECT_EQ(inserted.decision, WorkloadResultCacheDecision::cache_write);
	EXPECT_EQ(inserted.writes, 1u);
	EXPECT_EQ(inserted.misses, 1u);
	EXPECT_EQ(inserted.inserts, 1u);
	EXPECT_TRUE(updated.valid);
	EXPECT_EQ(updated.writes, 2u);
	EXPECT_EQ(updated.hits, 1u);
	EXPECT_EQ(updated.misses, 1u);
	EXPECT_EQ(updated.updates, 1u);
	EXPECT_EQ(updated.evictions, 0u);
	ASSERT_EQ(updated.entries.size(), 1u);
	EXPECT_EQ(workload_result_cache_find(updated, key), 0u);
	EXPECT_EQ(updated.entries[0].record.sample_count, 2u);
	EXPECT_EQ(updated.entries[0].record.best_backend, "cuda_batch");
	EXPECT_EQ(updated.entries[0].last_sequence, 2u);
	EXPECT_EQ(updated.entries[0].use_count, 2u);
}

TEST(WorkloadResultCache, EvictsLeastRecentlyUsedEntryAtCapacity)
{
	const WorkloadHardwareConfig hardware = make_hardware();
	const WorkloadResultCacheKey first = make_key(hardware, 0x1111111111111111ull);
	const WorkloadResultCacheKey second = make_key(hardware, 0x3333333333333333ull);
	const WorkloadResultCacheKey third = make_key(hardware, 0x5555555555555555ull);
	WorkloadResultCacheState state =
	    update_workload_result_cache({}, make_record(first, 100u, 80u, 90u), 2u);
	state = update_workload_result_cache(state, make_record(second, 100u, 80u, 90u), 2u);
	state = update_workload_result_cache(state, make_record(first, 100u, 70u, 60u, 2u), 2u);
	state = update_workload_result_cache(state, make_record(third, 100u, 80u, 90u), 2u);

	EXPECT_TRUE(state.valid);
	EXPECT_EQ(state.writes, 4u);
	EXPECT_EQ(state.hits, 1u);
	EXPECT_EQ(state.misses, 3u);
	EXPECT_EQ(state.inserts, 3u);
	EXPECT_EQ(state.updates, 1u);
	EXPECT_EQ(state.evictions, 1u);
	ASSERT_EQ(state.entries.size(), 2u);
	EXPECT_LT(workload_result_cache_find(state, first), state.entries.size());
	EXPECT_EQ(workload_result_cache_find(state, second), state.entries.size());
	EXPECT_LT(workload_result_cache_find(state, third), state.entries.size());
}

TEST(WorkloadResultCache, SelectsBestBackendFromCostUnits)
{
	EXPECT_EQ(workload_result_cache_best_backend(10u, 20u, 30u), "cpu_jit");
	EXPECT_EQ(workload_result_cache_best_backend(20u, 20u, 30u), "cpu_jit");
	EXPECT_EQ(workload_result_cache_best_backend(100u, 20u, 30u), "cuda");
	EXPECT_EQ(workload_result_cache_best_backend(100u, 30u, 20u), "cuda_batch");
	EXPECT_EQ(workload_result_cache_best_backend(100u, 20u, 20u), "cuda");
}

TEST(WorkloadResultCache, JsonIsStableAndTimingFree)
{
	const WorkloadResultCacheKey key = make_key(make_hardware());
	const WorkloadResultCacheState state = update_workload_result_cache(
	    update_workload_result_cache({}, make_record(key, 100u, 80u, 90u), 2u),
	    make_record(key, 100u, 70u, 60u, 2u), 2u);
	const std::string json = to_workload_result_cache_json(state);
	EXPECT_EQ(json, to_workload_result_cache_json(state));

	const std::vector<const char*> expected = {
	    "\"decision\":\"cache_write\"", "\"writes\":2",       "\"hits\":1",
	    "\"misses\":1",                 "\"inserts\":1",       "\"updates\":1",
	    "\"evictions\":0",              "\"best_backend\":\"cuda_batch\"",
	    "\"sample_count\":2"};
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
