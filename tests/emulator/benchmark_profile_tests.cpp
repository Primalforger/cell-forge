#include "benchmark_profile.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

void expect_contains(const std::string& text, const std::string& value)
{
	EXPECT_NE(text.find(value), std::string::npos) << value;
}

cellforge::BenchmarkSnapshot sample_snapshot()
{
	cellforge::BenchmarkIdentity identity;
	identity.label = "homebrew_ppu_16";
	identity.image = "tests/ppu/data/homebrew.elf";
	identity.max_steps = 16;
	identity.run_frames = 0;
	cellforge::PerformanceStats performance;
	performance.ppu_steps = 5;
	performance.guest_time_ns = 5;
	performance.workload_latency_ns = 5;
	return cellforge::make_benchmark_snapshot(identity, performance);
}

}

TEST(BenchmarkProfile, JsonIncludesSubsystemAndTotalGroups)
{
	const std::string json = cellforge::to_benchmark_report_json(sample_snapshot(), nullptr);
	expect_contains(json, "\"snapshot\"");
	expect_contains(json, "\"identity\"");
	expect_contains(json, "\"subsystems\"");
	expect_contains(json, "\"ppu\"");
	expect_contains(json, "\"spu\"");
	expect_contains(json, "\"scheduler\"");
	expect_contains(json, "\"memory\"");
	expect_contains(json, "\"rsx\"");
	expect_contains(json, "\"system\"");
	expect_contains(json, "\"host_loop\"");
	expect_contains(json, "\"totals\"");
	expect_contains(json, "\"performance\"");
	expect_contains(json, "\"ppu_steps_per_guest_second\":1000000000.000000");
}

TEST(BenchmarkProfile, ZeroCountersKeepRatesFinite)
{
	cellforge::BenchmarkIdentity identity;
	identity.label = "empty";
	const cellforge::BenchmarkSnapshot snapshot =
	    cellforge::make_benchmark_snapshot(identity, cellforge::PerformanceStats{});
	const std::string json = cellforge::to_benchmark_snapshot_json(snapshot);
	expect_contains(json, "\"ppu_steps_per_guest_second\":0.000000");
	expect_contains(json, "\"spu_steps_per_guest_second\":0.000000");
	expect_contains(json, "\"ppu_work_share\":0.000000");
	expect_contains(json, "\"loop_present_share\":0.000000");
}

TEST(BenchmarkProfile, BuildsSnapshotFromExistingCounters)
{
	cellforge::BenchmarkIdentity identity;
	identity.label = "load";
	identity.image = "tests/ppu/data/homebrew.elf";
	identity.max_steps = 4096;
	identity.run_frames = 2;
	cellforge::PerformanceStats performance;
	performance.ppu_steps = 12;
	performance.spu_steps = 34;
	performance.spu_dma_transfers = 5;
	performance.frame_flips = 6;
	performance.guest_time_ns = 78;
	const cellforge::BenchmarkSnapshot snapshot =
	    cellforge::make_benchmark_snapshot(identity, performance);
	EXPECT_EQ(snapshot.identity.label, "load");
	EXPECT_EQ(snapshot.identity.image, "tests/ppu/data/homebrew.elf");
	EXPECT_EQ(snapshot.identity.max_steps, 4096u);
	EXPECT_EQ(snapshot.identity.run_frames, 2u);
	EXPECT_EQ(snapshot.performance.ppu_steps, 12u);
	EXPECT_EQ(snapshot.performance.spu_steps, 34u);
	EXPECT_EQ(snapshot.performance.spu_dma_transfers, 5u);
	EXPECT_EQ(snapshot.performance.frame_flips, 6u);
	EXPECT_EQ(snapshot.performance.guest_time_ns, 78u);
}

TEST(BenchmarkProfile, LoadsLocalBaselineRows)
{
	std::vector<cellforge::BenchmarkBaselineRow> rows;
	std::string error;
	const std::string path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                         "/benchmark_baselines.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_baselines(path, rows, error)) << error;
	ASSERT_EQ(rows.size(), 1u);
	EXPECT_EQ(rows[0].label, "homebrew_ppu_16");
	EXPECT_EQ(rows[0].image, "tests/ppu/data/homebrew.elf");
	EXPECT_EQ(rows[0].max_steps, 16u);
	EXPECT_EQ(rows[0].ppu_steps, 5u);
	EXPECT_EQ(rows[0].spu_steps, 0u);
	EXPECT_EQ(rows[0].dma_transfers, 0u);
	EXPECT_EQ(rows[0].frame_flips, 0u);
	EXPECT_EQ(rows[0].guest_time_ns, 5u);
	EXPECT_NE(cellforge::find_benchmark_baseline(rows, "homebrew_ppu_16"), nullptr);
	EXPECT_EQ(cellforge::find_benchmark_baseline(rows, "missing"), nullptr);
}

TEST(BenchmarkProfile, RejectsMalformedBaselineRows)
{
	const std::filesystem::path path =
	    std::filesystem::temp_directory_path() / "cellforge_benchmark_baselines_malformed.tsv";
	{
		std::ofstream out(path, std::ios::binary);
		ASSERT_TRUE(out.good());
		out << "label\timage\tmax_steps\tppu_steps\tspu_steps\tdma_transfers\tframe_flips\t"
		       "guest_time_ns\n"
		    << "bad\trow\n";
	}
	std::vector<cellforge::BenchmarkBaselineRow> rows;
	std::string error;
	EXPECT_FALSE(cellforge::load_benchmark_baselines(path.string(), rows, error));
	EXPECT_TRUE(rows.empty());
	EXPECT_FALSE(error.empty());
	std::filesystem::remove(path);
}

TEST(BenchmarkProfile, ComparisonReportsDeltasWithoutThresholds)
{
	const cellforge::BenchmarkSnapshot baseline_match = sample_snapshot();
	std::vector<cellforge::BenchmarkBaselineRow> rows;
	std::string error;
	const std::string path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                         "/benchmark_baselines.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_baselines(path, rows, error)) << error;
	const cellforge::BenchmarkBaselineRow* baseline =
	    cellforge::find_benchmark_baseline(rows, baseline_match.identity.label);
	ASSERT_NE(baseline, nullptr);
	const cellforge::BenchmarkComparison matching =
	    cellforge::compare_benchmark_snapshot(baseline_match, *baseline);
	EXPECT_EQ(matching.status, "match");
	EXPECT_EQ(matching.ppu_steps_delta, 0);
	EXPECT_EQ(matching.guest_time_ns_delta, 0);

	cellforge::BenchmarkSnapshot changed = baseline_match;
	changed.performance.ppu_steps = 7;
	changed.performance.guest_time_ns = 9;
	const cellforge::BenchmarkComparison comparison =
	    cellforge::compare_benchmark_snapshot(changed, *baseline);
	EXPECT_EQ(comparison.status, "changed");
	EXPECT_EQ(comparison.ppu_steps_delta, 2);
	EXPECT_EQ(comparison.guest_time_ns_delta, 4);
	const std::string json = cellforge::to_benchmark_comparison_json(comparison);
	expect_contains(json, "\"status\":\"changed\"");
	expect_contains(json, "\"ppu_steps\":2");
	expect_contains(json, "\"guest_time_ns\":4");
}

TEST(BenchmarkProfile, JsonEscapesIdentityStrings)
{
	cellforge::BenchmarkIdentity identity;
	identity.label = "quote\"slash\\";
	identity.image = "C:\\fixtures\\homebrew.elf";
	const cellforge::BenchmarkSnapshot snapshot =
	    cellforge::make_benchmark_snapshot(identity, cellforge::PerformanceStats{});
	const std::string json = cellforge::to_benchmark_snapshot_json(snapshot);
	expect_contains(json, "\"label\":\"quote\\\"slash\\\\\"");
	expect_contains(json, "\"image\":\"C:\\\\fixtures\\\\homebrew.elf\"");
}

TEST(BenchmarkThreshold, LoadsLocalThresholdRows)
{
	std::vector<cellforge::BenchmarkThresholdRow> rows;
	std::string error;
	const std::string path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                         "/benchmark_thresholds.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_thresholds(path, rows, error)) << error;
	ASSERT_EQ(rows.size(), 1u);
	EXPECT_EQ(rows[0].label, "homebrew_ppu_16");
	EXPECT_EQ(rows[0].ppu_steps, 0u);
	EXPECT_EQ(rows[0].spu_steps, 0u);
	EXPECT_EQ(rows[0].dma_transfers, 0u);
	EXPECT_EQ(rows[0].frame_flips, 0u);
	EXPECT_EQ(rows[0].guest_time_ns, 0u);
	EXPECT_NE(cellforge::find_benchmark_thresholds(rows, "homebrew_ppu_16"), nullptr);
	EXPECT_EQ(cellforge::find_benchmark_thresholds(rows, "missing"), nullptr);
}

TEST(BenchmarkThreshold, RejectsMalformedThresholdRows)
{
	const std::filesystem::path path =
	    std::filesystem::temp_directory_path() / "cellforge_benchmark_thresholds_malformed.tsv";
	{
		std::ofstream out(path, std::ios::binary);
		ASSERT_TRUE(out.good());
		out << "label\tppu_steps\tspu_steps\tdma_transfers\tframe_flips\tguest_time_ns\n"
		    << "bad\trow\n";
	}
	std::vector<cellforge::BenchmarkThresholdRow> rows;
	std::string error;
	EXPECT_FALSE(cellforge::load_benchmark_thresholds(path.string(), rows, error));
	EXPECT_TRUE(rows.empty());
	EXPECT_FALSE(error.empty());
	std::filesystem::remove(path);
}

TEST(BenchmarkThreshold, RejectsDuplicateThresholdLabels)
{
	const std::filesystem::path path =
	    std::filesystem::temp_directory_path() / "cellforge_benchmark_thresholds_duplicate.tsv";
	{
		std::ofstream out(path, std::ios::binary);
		ASSERT_TRUE(out.good());
		out << "label\tppu_steps\tspu_steps\tdma_transfers\tframe_flips\tguest_time_ns\n"
		    << "duplicate\t0\t0\t0\t0\t0\n"
		    << "duplicate\t1\t1\t1\t1\t1\n";
	}
	std::vector<cellforge::BenchmarkThresholdRow> rows;
	std::string error;
	EXPECT_FALSE(cellforge::load_benchmark_thresholds(path.string(), rows, error));
	EXPECT_EQ(rows.size(), 1u);
	EXPECT_NE(error.find("duplicate threshold label"), std::string::npos);
	std::filesystem::remove(path);
}

TEST(BenchmarkThreshold, ExactBaselineMatchPassesAndReportOptionallyIncludesThresholds)
{
	const cellforge::BenchmarkSnapshot snapshot = sample_snapshot();
	std::vector<cellforge::BenchmarkBaselineRow> baselines;
	std::string error;
	const std::string baseline_path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                                   "/benchmark_baselines.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_baselines(baseline_path, baselines, error)) << error;
	const cellforge::BenchmarkBaselineRow* baseline =
	    cellforge::find_benchmark_baseline(baselines, snapshot.identity.label);
	ASSERT_NE(baseline, nullptr);
	const cellforge::BenchmarkComparison comparison =
	    cellforge::compare_benchmark_snapshot(snapshot, *baseline);
	std::vector<cellforge::BenchmarkThresholdRow> rows;
	const std::string threshold_path = std::string(CELLFORGE_BENCHMARK_TEST_DATA_DIR) +
	                                    "/benchmark_thresholds.tsv";
	ASSERT_TRUE(cellforge::load_benchmark_thresholds(threshold_path, rows, error)) << error;
	const cellforge::BenchmarkThresholdRow* thresholds =
	    cellforge::find_benchmark_thresholds(rows, snapshot.identity.label);
	ASSERT_NE(thresholds, nullptr);
	const cellforge::BenchmarkThresholdResult result =
	    cellforge::evaluate_benchmark_thresholds(comparison, *thresholds);
	EXPECT_EQ(result.status, "pass");
	EXPECT_TRUE(result.violations.empty());
	const std::string without_thresholds =
	    cellforge::to_benchmark_report_json(snapshot, &comparison);
	EXPECT_EQ(without_thresholds.find("\"thresholds\""), std::string::npos);
	const std::string with_thresholds =
	    cellforge::to_benchmark_report_json(snapshot, &comparison, &result);
	expect_contains(with_thresholds, "\"thresholds\"");
	expect_contains(with_thresholds, "\"status\":\"pass\"");
	expect_contains(with_thresholds, "\"violations\":[]");
}

TEST(BenchmarkThreshold, PositiveDeltaAtLimitPasses)
{
	cellforge::BenchmarkComparison comparison;
	comparison.baseline = "homebrew_ppu_16";
	comparison.ppu_steps_delta = 2;
	comparison.guest_time_ns_delta = 4;
	cellforge::BenchmarkThresholdRow thresholds;
	thresholds.ppu_steps = 2;
	thresholds.guest_time_ns = 4;
	const cellforge::BenchmarkThresholdResult result =
	    cellforge::evaluate_benchmark_thresholds(comparison, thresholds);
	EXPECT_EQ(result.status, "pass");
	EXPECT_TRUE(result.violations.empty());
}

TEST(BenchmarkThreshold, PositiveDeltaOverLimitRegressesWithOrderedViolations)
{
	cellforge::BenchmarkComparison comparison;
	comparison.baseline = "homebrew_ppu_16";
	comparison.ppu_steps_delta = 2;
	comparison.spu_steps_delta = 1;
	comparison.dma_transfers_delta = 1;
	comparison.frame_flips_delta = 1;
	comparison.guest_time_ns_delta = 4;
	const cellforge::BenchmarkThresholdResult result =
	    cellforge::evaluate_benchmark_thresholds(comparison, cellforge::BenchmarkThresholdRow{});
	EXPECT_EQ(result.status, "regression");
	ASSERT_EQ(result.violations.size(), 5u);
	EXPECT_EQ(result.violations[0].metric, "ppu_steps");
	EXPECT_EQ(result.violations[0].delta, 2);
	EXPECT_EQ(result.violations[1].metric, "spu_steps");
	EXPECT_EQ(result.violations[2].metric, "dma_transfers");
	EXPECT_EQ(result.violations[3].metric, "frame_flips");
	EXPECT_EQ(result.violations[4].metric, "guest_time_ns");
	EXPECT_EQ(result.violations[4].delta, 4);
	const std::string json = cellforge::to_benchmark_threshold_json(result);
	expect_contains(json, "\"status\":\"regression\"");
	expect_contains(json, "\"metric\":\"ppu_steps\",\"delta\":2,\"limit\":0");
}

TEST(BenchmarkThreshold, NegativeDeltaIsImprovement)
{
	cellforge::BenchmarkComparison comparison;
	comparison.baseline = "homebrew_ppu_16";
	comparison.ppu_steps_delta = -2;
	comparison.guest_time_ns_delta = -5;
	const cellforge::BenchmarkThresholdResult result =
	    cellforge::evaluate_benchmark_thresholds(comparison, cellforge::BenchmarkThresholdRow{});
	EXPECT_EQ(result.status, "pass");
	EXPECT_TRUE(result.violations.empty());
}

TEST(BenchmarkThreshold, ZeroBaselineUsesAbsoluteDelta)
{
	cellforge::BenchmarkComparison comparison;
	comparison.baseline = "homebrew_ppu_16";
	comparison.ppu_steps_delta = 1;
	cellforge::BenchmarkThresholdRow zero;
	const cellforge::BenchmarkThresholdResult exact =
	    cellforge::evaluate_benchmark_thresholds(comparison, zero);
	EXPECT_EQ(exact.status, "regression");
	ASSERT_EQ(exact.violations.size(), 1u);
	EXPECT_EQ(exact.violations[0].delta, 1);
	EXPECT_EQ(exact.violations[0].limit, 0u);
	zero.ppu_steps = 1;
	const cellforge::BenchmarkThresholdResult allowed =
	    cellforge::evaluate_benchmark_thresholds(comparison, zero);
	EXPECT_EQ(allowed.status, "pass");
	EXPECT_TRUE(allowed.violations.empty());
}
