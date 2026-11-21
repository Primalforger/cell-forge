#include "../../src/accelerator/comparison/cuda_result_comparison.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kTestProgramDigest = 0x9e3779b97f4a7c15ull;

std::array<std::uint64_t, kCudaStateDomainCount> matching_digests()
{
	return {
	    0x1111111111111111ull,
	    0x2222222222222222ull,
	    0x3333333333333333ull,
	    0x4444444444444444ull,
	    0x5555555555555555ull,
	    0x6666666666666666ull,
	};
}

std::array<std::uint32_t, kCudaStateDomainCount> matching_word_counts()
{
	return {4u, 8u, 16u, 2u, 1u, 1u};
}

std::array<CudaBackendResult, kCudaComparisonBackendCount> matching_results()
{
	std::array<CudaBackendResult, kCudaComparisonBackendCount> results{};
	for (std::size_t i = 0; i < kCudaComparisonBackendCount; ++i)
	{
		results[i] = make_cuda_backend_result(kCudaComparisonBackends[i], "benchmark_a.vector_add",
		                                      kTestProgramDigest, 12u, 42u, matching_digests(),
		                                      matching_word_counts());
	}
	return results;
}

}

TEST(CudaResultComparison, MatchesAcrossAllBackendsAndDomains)
{
	const auto results = matching_results();
	for (const CudaBackendResult& result : results)
	{
		EXPECT_TRUE(cuda_backend_result_valid(result));
	}
	EXPECT_TRUE(cuda_backend_results_equal(results[0], results[3]));

	const CudaResultComparison comparison = compare_cuda_results(results);
	EXPECT_TRUE(comparison.valid);
	EXPECT_TRUE(comparison.match);
	EXPECT_TRUE(comparison.mismatches.empty());
	EXPECT_EQ(comparison.workload, "benchmark_a.vector_add");
	EXPECT_EQ(comparison.program_digest, kTestProgramDigest);
	EXPECT_EQ(comparison.steps, 12u);
	EXPECT_EQ(comparison.signal, 42u);
}

TEST(CudaResultComparison, ReportsMismatchingDomainsInCanonicalOrder)
{
	auto results = matching_results();
	results[2].states[static_cast<std::size_t>(CudaStateDomain::memory)].digest =
	    0xaaaaaaaaaaaaaaaau;
	results[3].states[static_cast<std::size_t>(CudaStateDomain::status)].word_count = 2u;

	const CudaResultComparison comparison = compare_cuda_results(results);
	EXPECT_TRUE(comparison.valid);
	EXPECT_FALSE(comparison.match);
	EXPECT_EQ(comparison.mismatches,
	          (std::vector<CudaStateDomain>{CudaStateDomain::memory, CudaStateDomain::status}));
}

TEST(CudaResultComparison, RejectsIncompleteOrInconsistentRecords)
{
	auto results = matching_results();
	results[1].valid = false;
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[2].backend = CudaComparisonBackend::interpreter;
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[2].workload = "benchmark_b.other";
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[3].program_digest += 1u;
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[1].steps += 1u;
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[0].signal = 0x4000u;
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[0].states[static_cast<std::size_t>(CudaStateDomain::dma)].domain =
	    CudaStateDomain::status;
	EXPECT_FALSE(cuda_backend_result_valid(results[0]));
	EXPECT_FALSE(compare_cuda_results(results).valid);

	results = matching_results();
	results[0].states[static_cast<std::size_t>(CudaStateDomain::registers)].word_count =
	    kCudaMaxStateWords + 1u;
	EXPECT_FALSE(cuda_backend_result_valid(results[0]));
}

TEST(CudaResultComparison, PreservesDeterministicDigestsAndMetadata)
{
	const auto results = matching_results();
	const CudaResultComparison comparison = compare_cuda_results(results);
	EXPECT_EQ(comparison, compare_cuda_results(matching_results()));

	auto changed = results;
	changed[1].states[static_cast<std::size_t>(CudaStateDomain::registers)].digest += 1u;
	EXPECT_FALSE(cuda_backend_results_equal(changed[0], changed[1]));
	EXPECT_NE(comparison, compare_cuda_results(changed));

	EXPECT_EQ(cuda_comparison_backend_name(CudaComparisonBackend::interpreter), "interpreter");
	EXPECT_EQ(cuda_comparison_backend_name(CudaComparisonBackend::cpu_jit), "cpu_jit");
	EXPECT_EQ(cuda_comparison_backend_name(CudaComparisonBackend::single_cuda), "single_cuda");
	EXPECT_EQ(cuda_comparison_backend_name(CudaComparisonBackend::batched_cuda), "batched_cuda");
	EXPECT_EQ(cuda_state_domain_name(CudaStateDomain::local_store), "local_store");
	EXPECT_EQ(cuda_state_domain_name(CudaStateDomain::channels), "channels");
}

TEST(CudaResultComparison, JsonIsStableAndDomainComplete)
{
	const CudaResultComparison comparison = compare_cuda_results(matching_results());
	const std::string json = to_cuda_result_comparison_json(comparison);
	EXPECT_EQ(json, to_cuda_result_comparison_json(comparison));
	EXPECT_EQ(json, to_cuda_result_comparison_json(compare_cuda_results(matching_results())));

	const char* expected[] = {
	    "\"schema\":1",    "\"valid\":true",   "\"match\":true", "\"workload\"",
	    "\"program_digest\"", "\"steps\":12",  "\"signal\":42", "\"backends\"",
	    "\"interpreter\"", "\"cpu_jit\"",      "\"single_cuda\"", "\"batched_cuda\"",
	    "\"domains\"",     "\"registers\"",    "\"local_store\"", "\"memory\"",
	    "\"dma\"",         "\"channels\"",     "\"status\"",     "\"mismatches\"",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",   "\"us\"",       "\"ms\"",    "\"hz\"",
	    "\"fps\"",  "\"gpu\"",  "\"vulkan\"",   "\"latency\"", "\"speedup\"",
	    "\"utilization\"", "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
