#include "runtime_mode.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace {

void expect_contains(const std::string& text, const std::string& value)
{
	EXPECT_NE(text.find(value), std::string::npos) << value;
}

cellforge::RuntimeBuildInfo sample_build()
{
	return cellforge::RuntimeBuildInfo{"TestDebug", true, false, true};
}

}

TEST(RuntimeMode, DefaultsAreNormalCpu)
{
	const auto config = cellforge::make_runtime_mode_config(cellforge::RuntimeMode::normal, "cpu", sample_build());
	EXPECT_EQ(config.selected, cellforge::RuntimeMode::normal);
	EXPECT_EQ(config.backend, "cpu");
	ASSERT_EQ(config.effective_modes.size(), 1);
	EXPECT_EQ(config.effective_modes[0], "normal");
	EXPECT_FALSE(config.debug);
	EXPECT_FALSE(config.trace);
	EXPECT_FALSE(config.validation);
	EXPECT_FALSE(config.deterministic);
	EXPECT_FALSE(config.benchmark);
	EXPECT_FALSE(config.gpu_validation);
	EXPECT_TRUE(config.diagnostics.empty());
}

TEST(RuntimeMode, ParseAcceptsCanonicalNamesAndAliases)
{
	const std::vector<std::pair<std::string, cellforge::RuntimeMode>> cases{
		{"normal", cellforge::RuntimeMode::normal},
		{"debug", cellforge::RuntimeMode::debug},
		{"trace", cellforge::RuntimeMode::trace},
		{"validation", cellforge::RuntimeMode::validation},
		{"validate", cellforge::RuntimeMode::validation},
		{"deterministic", cellforge::RuntimeMode::deterministic},
		{"benchmark", cellforge::RuntimeMode::benchmark},
		{"gpu-validation", cellforge::RuntimeMode::gpu_validation},
		{"validate-gpu", cellforge::RuntimeMode::gpu_validation},
	};
	for (const auto& test_case : cases) {
		cellforge::RuntimeMode mode = cellforge::RuntimeMode::normal;
		std::string error;
		ASSERT_TRUE(cellforge::parse_runtime_mode(test_case.first, mode, error)) << test_case.first;
		EXPECT_EQ(mode, test_case.second) << test_case.first;
	}
}

TEST(RuntimeMode, ParseRejectsUnknownModeOrBackend)
{
	cellforge::RuntimeMode mode = cellforge::RuntimeMode::normal;
	std::string error;
	EXPECT_FALSE(cellforge::parse_runtime_mode("unknown", mode, error));
	EXPECT_EQ(error, "unknown runtime mode 'unknown'");

	std::string backend;
	EXPECT_FALSE(cellforge::parse_runtime_backend("rocm", backend, error));
	EXPECT_EQ(error, "unknown execution backend 'rocm'");
}

TEST(RuntimeMode, BuildInfoIsReportedFromExplicitValues)
{
	const auto config = cellforge::make_runtime_mode_config(cellforge::RuntimeMode::normal, "cpu", sample_build());
	const std::string json = cellforge::to_runtime_mode_report_json(config);
	expect_contains(json, "\"build\":{\"type\":\"TestDebug\",\"cuda\":true,\"llvm\":false,\"vulkan\":true}");

	const cellforge::RuntimeBuildInfo defaults;
	EXPECT_EQ(defaults.type, CELLFORGE_BUILD_TYPE);
	EXPECT_EQ(defaults.cuda, CELLFORGE_BUILD_CUDA != 0);
	EXPECT_EQ(defaults.llvm, CELLFORGE_BUILD_LLVM != 0);
	EXPECT_EQ(defaults.vulkan, CELLFORGE_BUILD_VULKAN != 0);
}

TEST(RuntimeMode, ValidationAndBenchmarkModesAreDeterministic)
{
	const auto validation = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::validation, "cpu", sample_build());
	EXPECT_TRUE(validation.validation);
	EXPECT_TRUE(validation.deterministic);
	EXPECT_FALSE(validation.benchmark);

	const auto benchmark = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::benchmark, "cpu", sample_build());
	EXPECT_TRUE(benchmark.benchmark);
	EXPECT_TRUE(benchmark.deterministic);
	EXPECT_FALSE(benchmark.validation);

	for (const auto& config : {validation, benchmark}) {
		bool has_deterministic = false;
		for (const auto& mode : config.effective_modes) {
			has_deterministic = has_deterministic || mode == "deterministic";
		}
		EXPECT_TRUE(has_deterministic);
	}
}

TEST(RuntimeMode, TraceAndDebugModesExposeTheirEffects)
{
	const auto trace = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::trace, "cpu", sample_build());
	EXPECT_TRUE(trace.trace);
	EXPECT_FALSE(trace.debug);

	const auto debug = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::debug, "cpu", sample_build());
	EXPECT_TRUE(debug.debug);
	EXPECT_FALSE(debug.trace);
}

TEST(RuntimeMode, GpuValidationModeFallsBackWhenBackendUnavailable)
{
	const auto config = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::gpu_validation, "cuda", sample_build());
	EXPECT_TRUE(config.gpu_validation);
	EXPECT_TRUE(config.validation);
	EXPECT_TRUE(config.deterministic);
	ASSERT_EQ(config.diagnostics.size(), 1);
	EXPECT_EQ(config.diagnostics[0].status, "cpu_fallback");
	EXPECT_EQ(config.diagnostics[0].reason, "accelerator_unavailable");
	EXPECT_EQ(config.diagnostics[0].backend, "cuda");

	const std::string json = cellforge::to_runtime_mode_report_json(config);
	expect_contains(json, "\"backend\":\"cuda\"");
	expect_contains(json, "\"backend_available\":false");
	expect_contains(json, "\"reason\":\"accelerator_unavailable\"");
}

TEST(RuntimeMode, ReportJsonIsDeterministicAndAdditive)
{
	const auto config = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::validation, "cpu", sample_build());
	const std::string first = cellforge::to_runtime_mode_report_json(config);
	const std::string second = cellforge::to_runtime_mode_report_json(config);
	EXPECT_EQ(first, second);
	expect_contains(first, "\"schema\":1");
	expect_contains(first, "\"selected_mode\":\"validation\"");
	expect_contains(first, "\"effective_modes\":[\"validation\",\"deterministic\"]");
	expect_contains(first, "\"runtime\":{\"backend\":\"cpu\"");
	expect_contains(first, "\"diagnostics\":[]");
	expect_contains(cellforge::to_runtime_mode_text(config),
	                "validation backend=cpu effective=validation,deterministic");
}

TEST(RuntimeMode, BenchmarkModeRequiresBenchmarkReport)
{
	std::string error;
	const auto config = cellforge::make_runtime_mode_config(
	    cellforge::RuntimeMode::benchmark, "cpu", sample_build());
	EXPECT_FALSE(cellforge::validate_runtime_mode(config, false, error));
	EXPECT_EQ(error, "--mode benchmark requires --benchmark");
	EXPECT_TRUE(cellforge::validate_runtime_mode(config, true, error));
}
