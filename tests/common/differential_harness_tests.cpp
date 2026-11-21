#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "../common/differential_harness.h"
#include "../ppu/ppu_differential_harness.h"
#include "../spu/spu_differential_harness.h"
#include "../rsx/rsx_frame_compare.h"

TEST(PpuJit, DifferentialHarnessParity)
{
	cellforge::memory::MemorySpace interpreter_mem;
	cellforge::memory::MemorySpace candidate_mem;
	cellforge::ppu::PpuState interpreter(interpreter_mem);
	cellforge::ppu::PpuState candidate(candidate_mem);
	const std::vector<std::uint32_t> words = cellforge::ppu::testutil::arithmetic_program(32);
	cellforge::ppu::testutil::seed_states(interpreter, candidate, words, 0x5050505050505050ull,
	                                      0x123456789abcdef0ull);
	const auto differential = cellforge::ppu::testutil::run(interpreter, candidate, 64);
	const auto report = cellforge::ppu::testutil::compare(differential);
	report.expect_empty("PpuJit.DifferentialHarnessParity");
}

TEST(SpuJit, DifferentialHarnessParity)
{
	cellforge::spu::SpuState interpreter;
	cellforge::spu::SpuState candidate;
	const std::vector<std::uint32_t> words = cellforge::spu::testutil::arithmetic_program(32);
	cellforge::spu::testutil::seed_states(interpreter, candidate, words, 0x6060606060606060ull);
	const auto differential = cellforge::spu::testutil::run(interpreter, candidate, 64);
	const auto report = cellforge::spu::testutil::compare(differential);
	report.expect_empty("SpuJit.DifferentialHarnessParity");
}

TEST(RsxVulkanBackend, MatchesCpuReferenceThroughHarness)
{
	cellforge::rsx::CpuRasterConfig config{4, 4};
	const std::array<cellforge::rsx::CpuRasterVertex, 3> triangle{
	    cellforge::rsx::testutil::vertex_w(-1.f, 1.f, 1.f, {1.f, 0.f, 0.f, 1.f}),
	    cellforge::rsx::testutil::vertex_w(1.f, 1.f, 2.f, {0.f, 1.f, 0.f, 1.f}),
	    cellforge::rsx::testutil::vertex_w(-1.f, -1.f, 4.f, {0.f, 0.f, 1.f, 1.f}),
	};
	cellforge::rsx::testutil::expect_cpu_vulkan_match(
	    "RsxVulkanBackend.MatchesCpuReferenceThroughHarness", triangle, config, {2, 1});
}
