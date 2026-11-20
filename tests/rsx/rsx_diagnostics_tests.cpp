#include <gtest/gtest.h>

#include "../../src/rsx/diagnostics.h"
#include "../../src/rsx/draw_pipeline.h"

using namespace cellforge::rsx;

namespace {

TEST(RsxDiagnostics, CommandTraceKeepsNewestEntries)
{
	CommandTrace trace(3);
	for (u32 i = 0; i < 5; ++i)
	{
		RegisterPair pair;
		pair.reg = 0x1808 + i * 4;
		pair.value = i;
		pair.packet_start_reg = 0x1808;
		pair.packet_index = i;
		pair.packet_count = 1;
		trace.record(pair);
	}

	EXPECT_EQ(trace.size(), 3u);
	EXPECT_EQ(trace.total_entries(), 5u);
	EXPECT_EQ(trace.dropped_entries(), 2u);
	EXPECT_TRUE(trace.truncated());

	const std::string json = trace.to_json();
	EXPECT_NE(json.find("\"sequence\":2"), std::string::npos);
	EXPECT_NE(json.find("\"sequence\":3"), std::string::npos);
	EXPECT_NE(json.find("\"sequence\":4"), std::string::npos);
	EXPECT_EQ(json.find("\"sequence\":1"), std::string::npos);
}

TEST(RsxDiagnostics, DrawStatisticsAggregateRangesAndCommands)
{
	DrawStatistics stats;

	ResolvedDraw draw;
	draw.draw.primitive = PrimitiveType::triangles;
	draw.draw.command = DrawCommand::array;
	draw.ranges.push_back(ResolvedRange{0, 3});
	draw.ranges.push_back(ResolvedRange{3, 3});
	stats.observe(draw, 0, 48);

	ResolvedDraw empty;
	empty.draw.primitive = PrimitiveType::points;
	empty.draw.command = DrawCommand::indexed;
	stats.observe(empty, 6, 0);

	EXPECT_EQ(stats.draw_calls, 2u);
	EXPECT_EQ(stats.ranges, 2u);
	EXPECT_EQ(stats.vertices, 6u);
	EXPECT_EQ(stats.index_values, 6u);
	EXPECT_EQ(stats.vertex_bytes, 48u);
	EXPECT_EQ(stats.draws_without_ranges, 1u);
	EXPECT_EQ(stats.primitive_counts[static_cast<std::size_t>(PrimitiveType::triangles)], 1u);
	EXPECT_EQ(stats.primitive_counts[static_cast<std::size_t>(PrimitiveType::points)], 1u);
	EXPECT_EQ(stats.command_counts[static_cast<std::size_t>(DrawCommand::array)], 1u);
	EXPECT_EQ(stats.command_counts[static_cast<std::size_t>(DrawCommand::indexed)], 1u);
}

TEST(RsxDiagnostics, FrameTimingTracksFlipGaps)
{
	FrameTiming timing;
	timing.begin(1000);
	timing.record_flip(1000, 10);
	timing.record_flip(4000, 20);
	timing.record_flip(9000, 30);
	timing.finish(10000);

	EXPECT_EQ(timing.flip_count(), 3u);
	EXPECT_EQ(timing.run_ns(), 9000u);
	EXPECT_EQ(timing.first_flip_ns(), 1000u);
	EXPECT_EQ(timing.last_flip_ns(), 9000u);
	EXPECT_EQ(timing.max_gap_ns(), 5000u);
	EXPECT_EQ(timing.average_gap_ns(), 4000u);
	EXPECT_EQ(timing.first_flip_guest_ns(), 10u);
	EXPECT_EQ(timing.last_flip_guest_ns(), 30u);
}

TEST(RsxDiagnostics, StatsJsonIncludesDrawsFramesAndTrace)
{
	DrawStatistics stats;
	ResolvedDraw draw;
	draw.draw.primitive = PrimitiveType::triangles;
	draw.draw.command = DrawCommand::array;
	draw.ranges.push_back(ResolvedRange{0, 3});
	stats.observe(draw, 0, 24);

	FrameTiming timing;
	timing.begin(1000);
	timing.record_flip(1000, 10);
	timing.record_flip(4000, 20);
	timing.finish(5000);

	const std::string json = to_rsx_stats_json(stats, timing, 2, 4096, 10, 1);
	EXPECT_NE(json.find("\"draw_calls\":1"), std::string::npos);
	EXPECT_NE(json.find("\"vertices\":3"), std::string::npos);
	EXPECT_NE(json.find("\"invalid_primitives\":2"), std::string::npos);
	EXPECT_NE(json.find("\"total_entries\":10"), std::string::npos);
	EXPECT_NE(json.find("\"dropped_entries\":1"), std::string::npos);
	EXPECT_NE(json.find("\"truncated\":true"), std::string::npos);
	EXPECT_NE(json.find("\"triangles\":1"), std::string::npos);
	EXPECT_NE(json.find("\"flip_count\":2"), std::string::npos);
	EXPECT_NE(json.find("\"max_gap_ns\":3000"), std::string::npos);
	EXPECT_NE(json.find("\"run_ns\":4000"), std::string::npos);
}

} // namespace
