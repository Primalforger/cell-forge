#include "performance_stats.h"

#include <gtest/gtest.h>

#include <string>

namespace {

void expect_contains(const std::string& text, const std::string& value)
{
	EXPECT_NE(text.find(value), std::string::npos) << value;
}

}

TEST(PerformanceStats, JsonIncludesAllMetricGroups)
{
	cellforge::PerformanceStats stats;
	stats.ppu_steps = 10;
	stats.spu_steps = 20;
	stats.guest_time_ns = 1'000'000'000ull;
	const std::string json = cellforge::to_performance_stats_json(stats);

	expect_contains(json, "\"throughput\"");
	expect_contains(json, "\"workload\"");
	expect_contains(json, "\"dma\"");
	expect_contains(json, "\"memory\"");
	expect_contains(json, "\"synchronization\"");
	expect_contains(json, "\"frame\"");
	expect_contains(json, "\"loop\"");
	expect_contains(json, "\"utilization\"");
	expect_contains(json, "\"ppu_steps_per_guest_second\"");
	expect_contains(json, "\"spu_steps_per_guest_second\"");
	expect_contains(json, "\"latency_ns\"");
	expect_contains(json, "\"bytes_per_guest_second\"");
	expect_contains(json, "\"proxy_bytes_per_guest_second\"");
	expect_contains(json, "\"max_gap_ns\"");
	expect_contains(json, "\"average_gap_ns\"");
	expect_contains(json, "\"late_frames\"");
	expect_contains(json, "\"ppu_work_share\"");
	expect_contains(json, "\"spu_work_share\"");
	expect_contains(json, "\"loop_present_share\"");
}

TEST(PerformanceStats, ZeroTimeKeepsRatesFinite)
{
	const std::string json = cellforge::to_performance_stats_json(cellforge::PerformanceStats{});
	expect_contains(json, "\"ppu_steps_per_guest_second\":0.000000");
	expect_contains(json, "\"spu_steps_per_guest_second\":0.000000");
	expect_contains(json, "\"bytes_per_guest_second\":0.000000");
	expect_contains(json, "\"proxy_bytes_per_guest_second\":0.000000");
	expect_contains(json, "\"ppu_work_share\":0.000000");
	expect_contains(json, "\"spu_work_share\":0.000000");
	expect_contains(json, "\"loop_present_share\":0.000000");
}

TEST(PerformanceStats, DerivesRatesSharesAndWorkloadFromCounters)
{
	cellforge::PerformanceStats stats;
	stats.ppu_steps = 100;
	stats.spu_steps = 300;
	stats.callback_steps = 100;
	stats.guest_time_ns = 2'000'000'000ull;
	stats.workload_latency_ns = stats.guest_time_ns;
	stats.spu_dma_get_bytes = 1'000'000'000ull;
	stats.spu_dma_put_bytes = 1'000'000'000ull;
	stats.memory_proxy_bytes = 4'000'000'000ull;
	stats.loop_frames = 4;
	stats.loop_presents = 2;
	const std::string json = cellforge::to_performance_stats_json(stats);

	expect_contains(json, "\"ppu_steps_per_guest_second\":50.000000");
	expect_contains(json, "\"spu_steps_per_guest_second\":150.000000");
	expect_contains(json, "\"latency_ns\":2000000000");
	expect_contains(json, "\"steps\":500");
	expect_contains(json, "\"bytes_per_guest_second\":1000000000.000000");
	expect_contains(json, "\"proxy_bytes_per_guest_second\":2000000000.000000");
	expect_contains(json, "\"ppu_work_share\":0.250000");
	expect_contains(json, "\"spu_work_share\":0.750000");
	expect_contains(json, "\"loop_present_share\":0.500000");
}
