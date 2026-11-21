#include "../../src/accelerator/profile/workload_profile.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

std::vector<spu::u32> vector_add_words()
{
	return {
	    0x41000083u,
	    0x41800103u,
	    0x41000804u,
	    0x41801004u,
	    0x18010185u,
	    7u,
	};
}

std::vector<spu::u32> loop_words()
{
	return {
	    0x40800003u,
	    0x40800204u,
	    0x40800086u,
	    0x1c00c183u,
	    0x08010304u,
	    0x4c000205u,
	    0x217ffe85u,
	    42u,
	};
}

std::vector<spu::u32> sync_words()
{
	return {
	    0x40800003u,
	    0x00400000u,
	    0x00600000u,
	    42u,
	};
}

WorkloadProfile vector_add_profile()
{
	return make_workload_profile_from_spu_ir("benchmark_a.vector_add",
	                                         translate_spu_ir(vector_add_words()), 0u, 0u, 0u, 32u,
	                                         16u, 512u, 8u);
}

}

TEST(WorkloadProfiler, BuildsProfileFromSafeSpuIrTranslation)
{
	const SpuIrTranslation translation = translate_spu_ir(vector_add_words());
	const WorkloadProfile profile = vector_add_profile();
	EXPECT_TRUE(translation.valid);
	EXPECT_TRUE(workload_profile_valid(profile));
	EXPECT_EQ(profile.workload, "benchmark_a.vector_add");
	EXPECT_EQ(profile.program_digest, translation.program_digest);
	EXPECT_EQ(profile.instruction_count, 6u);
	EXPECT_EQ(profile.scalar_instruction_count, 5u);
	EXPECT_EQ(profile.vector_instruction_count, 0u);
	EXPECT_EQ(profile.branch_instruction_count, 0u);
	EXPECT_EQ(profile.memory_instruction_count, 0u);
	EXPECT_EQ(profile.dma_instruction_count, 0u);
	EXPECT_EQ(profile.synchronization_instruction_count, 0u);
	EXPECT_EQ(profile.other_instruction_count, 1u);
	EXPECT_EQ(profile.program_bytes, 24u);
	EXPECT_EQ(profile.total_bytes, 584u);
	EXPECT_EQ(profile.independent_task_count, 8u);
	EXPECT_EQ(profile, vector_add_profile());
}

TEST(WorkloadProfiler, CapturesBranchAndSynchronizationMix)
{
	const WorkloadProfile loop =
	    make_workload_profile_from_spu_ir("benchmark_g.branch_heavy",
	                                      translate_spu_ir(loop_words()), 0u, 0u, 0u, 0u, 0u, 256u,
	                                      4u);
	EXPECT_TRUE(workload_profile_valid(loop));
	EXPECT_EQ(loop.instruction_count, 8u);
	EXPECT_EQ(loop.scalar_instruction_count, 6u);
	EXPECT_EQ(loop.branch_instruction_count, 1u);
	EXPECT_EQ(loop.synchronization_instruction_count, 0u);
	EXPECT_EQ(loop.other_instruction_count, 1u);

	const WorkloadProfile sync =
	    make_workload_profile_from_spu_ir("benchmark_h.synchronization",
	                                      translate_spu_ir(sync_words()), 0u, 0u, 0u, 0u, 0u, 128u,
	                                      2u);
	EXPECT_TRUE(workload_profile_valid(sync));
	EXPECT_EQ(sync.instruction_count, 4u);
	EXPECT_EQ(sync.scalar_instruction_count, 1u);
	EXPECT_EQ(sync.synchronization_instruction_count, 2u);
	EXPECT_EQ(sync.branch_instruction_count, 0u);
	EXPECT_EQ(sync.other_instruction_count, 1u);
}

TEST(WorkloadProfiler, DirectProfileAcceptsAllMixCategories)
{
	const WorkloadProfile profile =
	    make_workload_profile("synthetic.mixed", 0x9e3779b97f4a7c15ull, 10u, 2u, 3u, 1u, 2u, 1u, 1u,
	                          0u, 64u, 128u, 64u, 256u, 4u);
	EXPECT_TRUE(workload_profile_valid(profile));
	std::uint64_t mix_count = 0;
	std::uint64_t total_bytes = 0;
	EXPECT_TRUE(workload_profile_mix_count(profile, mix_count));
	EXPECT_EQ(mix_count, 10u);
	EXPECT_TRUE(workload_profile_total_bytes(profile, total_bytes));
	EXPECT_EQ(total_bytes, 512u);

	const WorkloadProfile mismatched_mix =
	    make_workload_profile("synthetic.mixed", 0x9e3779b97f4a7c15ull, 10u, 2u, 3u, 1u, 2u, 1u, 1u,
	                          1u, 64u, 128u, 64u, 256u, 4u);
	EXPECT_FALSE(workload_profile_valid(mismatched_mix));

	WorkloadProfile corrupted = profile;
	corrupted.total_bytes += 1u;
	EXPECT_FALSE(workload_profile_valid(corrupted));

	EXPECT_FALSE(workload_profile_valid(make_workload_profile(
	    "synthetic.mixed", 0x9e3779b97f4a7c15ull, 10u, 2u, 3u, 1u, 2u, 1u, 1u, 0u, 64u, 128u, 64u,
	    256u, 0u)));
	EXPECT_FALSE(workload_profile_valid(make_workload_profile(
	    "synthetic.mixed", 0x9e3779b97f4a7c15ull, 10u, 2u, 3u, 1u, 2u, 1u, 1u, 0u,
	    kWorkloadProfileMaxBytes + 1u, 128u, 64u, 256u, 4u)));
	EXPECT_FALSE(workload_profile_valid(make_workload_profile(
	    "synthetic.mixed", 0x9e3779b97f4a7c15ull, 10u, 2u, 3u, 1u, 2u, 1u, 1u, 0u, 64u,
	    std::numeric_limits<std::uint64_t>::max(), 1u, 256u, 4u)));
}

TEST(WorkloadProfiler, RejectsInvalidOrInconsistentIrProfiles)
{
	const WorkloadProfile invalid_translation =
	    make_workload_profile_from_spu_ir("invalid", translate_spu_ir({}), 0u, 0u, 0u, 0u, 0u, 0u,
	                                      1u);
	EXPECT_FALSE(workload_profile_valid(invalid_translation));

	WorkloadProfileIrCounts counts =
	    workload_profile_count_ir(translate_spu_ir(vector_add_words()));
	EXPECT_EQ(counts.scalar_instruction_count, 5u);
	EXPECT_EQ(counts.branch_instruction_count, 0u);
	EXPECT_EQ(counts.synchronization_instruction_count, 0u);
	EXPECT_EQ(counts.other_instruction_count, 1u);

	SpuIrTranslation inconsistent = translate_spu_ir(vector_add_words());
	inconsistent.branch_count += 1u;
	EXPECT_FALSE(workload_profile_valid(make_workload_profile_from_spu_ir(
	    "inconsistent", inconsistent, 0u, 0u, 0u, 32u, 16u, 512u, 8u)));

	EXPECT_FALSE(workload_profile_valid(make_workload_profile_from_spu_ir(
	    "too_many_vectors", translate_spu_ir(vector_add_words()), 2u, 0u, 0u, 32u, 16u, 512u, 8u)));
}

TEST(WorkloadProfiler, JsonIsStableAndMixCategoriesAreComplete)
{
	const WorkloadProfile profile = vector_add_profile();
	const std::string json = to_workload_profile_json(profile);
	EXPECT_EQ(json, to_workload_profile_json(profile));
	EXPECT_EQ(json, to_workload_profile_json(vector_add_profile()));

	const char* expected[] = {
	    "\"schema\":1",        "\"valid\":true",       "\"workload\":\"benchmark_a.vector_add\"",
	    "\"instruction_mix\"", "\"total\":6",          "\"scalar\":5",
	    "\"vector\":0",        "\"branch\":0",         "\"memory\":0",
	    "\"dma\":0",           "\"synchronization\":0", "\"other\":1",
	    "\"size\"",            "\"program\":24",       "\"input\":32",
	    "\"output\":16",       "\"local_store\":512",  "\"total\":584",
	    "\"independent_tasks\":8",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",   "\"us\"",       "\"ms\"",     "\"hz\"",
	    "\"fps\"",  "\"gpu\"",  "\"latency\"",  "\"speedup\"", "\"utilization\"",
	    "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
