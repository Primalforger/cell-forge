#include "accelerator_fallback.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace {

cellforge::AcceleratorWorkloadKey sample_key()
{
	return cellforge::AcceleratorWorkloadKey{"rsx.first_draw", "vulkan"};
}

cellforge::Rgba8Snapshot sample_frame(std::uint32_t width, std::uint32_t height, std::uint8_t value)
{
	cellforge::Rgba8Snapshot frame;
	frame.width = width;
	frame.height = height;
	frame.rgba8.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, value);
	return frame;
}

auto validating_with(const cellforge::AcceleratorTolerance& tolerance)
{
	return [tolerance](const cellforge::Rgba8Snapshot& reference,
	                   const cellforge::Rgba8Snapshot& candidate) {
		return cellforge::validate_rgba8(reference, candidate, tolerance);
	};
}

}

TEST(AcceleratorFallback, ValidatedCandidateIsAccepted)
{
	cellforge::AcceleratorFallbackPolicy policy;
	const auto reference = sample_frame(2, 2, 10);
	const auto candidate = sample_frame(2, 2, 10);
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, sample_key(), {}, [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); },
	    [&] { return std::optional<cellforge::Rgba8Snapshot>(candidate); }, validating_with({}));

	EXPECT_TRUE(result.ok);
	EXPECT_TRUE(result.used_accelerator);
	EXPECT_FALSE(result.used_cpu_fallback);
	EXPECT_EQ(result.output.rgba8, candidate.rgba8);
	EXPECT_EQ(result.diagnostic.status, "accelerator");
	EXPECT_EQ(result.diagnostic.reason, "accepted");
	EXPECT_EQ(result.diagnostic.state, cellforge::AcceleratorState::enabled);
	EXPECT_TRUE(result.diagnostic.validation.valid);
	EXPECT_TRUE(policy.enabled(sample_key()));
}

TEST(AcceleratorFallback, MismatchedCandidateFallsBackToCpu)
{
	cellforge::AcceleratorFallbackPolicy policy;
	const auto reference = sample_frame(2, 2, 10);
	auto candidate = sample_frame(2, 2, 10);
	candidate.rgba8[4] = 100;
	cellforge::AcceleratorTolerance tolerance;
	tolerance.max_differing_pixels = 0;
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, sample_key(), tolerance,
	    [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); },
	    [&] { return std::optional<cellforge::Rgba8Snapshot>(candidate); },
	    validating_with(tolerance));

	EXPECT_TRUE(result.ok);
	EXPECT_FALSE(result.used_accelerator);
	EXPECT_TRUE(result.used_cpu_fallback);
	EXPECT_EQ(result.output.rgba8, reference.rgba8);
	EXPECT_EQ(result.diagnostic.status, "cpu_fallback");
	EXPECT_EQ(result.diagnostic.reason, "output_mismatch");
	EXPECT_EQ(result.diagnostic.state, cellforge::AcceleratorState::disabled);
	EXPECT_EQ(result.diagnostic.validation.differing_pixels, 1);
	EXPECT_EQ(result.diagnostic.validation.worst_delta, 90);
	EXPECT_EQ(result.diagnostic.validation.first_offset, 4);
	EXPECT_FALSE(policy.enabled(sample_key()));
}

TEST(AcceleratorFallback, MismatchDisablesOnlyWorkloadBackendPair)
{
	cellforge::AcceleratorFallbackPolicy policy;
	const auto reference = sample_frame(2, 2, 10);
	auto candidate = sample_frame(2, 2, 10);
	candidate.rgba8[0] = 100;
	cellforge::AcceleratorTolerance tolerance;
	tolerance.max_differing_pixels = 0;
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, sample_key(), tolerance,
	    [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); },
	    [&] { return std::optional<cellforge::Rgba8Snapshot>(candidate); },
	    validating_with(tolerance));

	EXPECT_TRUE(result.used_cpu_fallback);
	EXPECT_FALSE(policy.enabled(sample_key()));
	EXPECT_TRUE(policy.enabled({"rsx.first_draw", "cpu-reference"}));
	EXPECT_TRUE(policy.enabled({"rsx.second_draw", "vulkan"}));
}

TEST(AcceleratorFallback, DisabledPairSkipsCandidate)
{
	cellforge::AcceleratorFallbackPolicy policy;
	policy.disable(sample_key());
	const auto reference = sample_frame(2, 2, 10);
	int candidate_calls = 0;
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, sample_key(), {}, [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); },
	    [&] {
		    ++candidate_calls;
		    return std::optional<cellforge::Rgba8Snapshot>(sample_frame(2, 2, 200));
	    }, validating_with({}));

	EXPECT_EQ(candidate_calls, 0);
	EXPECT_TRUE(result.ok);
	EXPECT_TRUE(result.used_cpu_fallback);
	EXPECT_EQ(result.output.rgba8, reference.rgba8);
	EXPECT_EQ(result.diagnostic.reason, "disabled_workload_backend");
	EXPECT_EQ(result.diagnostic.state, cellforge::AcceleratorState::disabled);
}

TEST(AcceleratorFallback, UnavailableCandidateFallsBackWithoutDisable)
{
	cellforge::AcceleratorFallbackPolicy policy;
	const auto reference = sample_frame(2, 2, 10);
	int candidate_calls = 0;
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, sample_key(), {}, [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); },
	    [&] {
		    ++candidate_calls;
		    return std::optional<cellforge::Rgba8Snapshot>();
	    }, validating_with({}));

	EXPECT_EQ(candidate_calls, 1);
	EXPECT_TRUE(result.ok);
	EXPECT_TRUE(result.used_cpu_fallback);
	EXPECT_EQ(result.diagnostic.reason, "accelerator_unavailable");
	EXPECT_EQ(result.diagnostic.state, cellforge::AcceleratorState::enabled);
	EXPECT_TRUE(policy.enabled(sample_key()));
}

TEST(AcceleratorFallback, MissingReferenceRejectsWithoutDisable)
{
	cellforge::AcceleratorFallbackPolicy policy;
	int candidate_calls = 0;
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, sample_key(), {}, [] { return std::optional<cellforge::Rgba8Snapshot>(); },
	    [&] {
		    ++candidate_calls;
		    return std::optional<cellforge::Rgba8Snapshot>(sample_frame(1, 1, 10));
	    }, validating_with({}));

	EXPECT_EQ(candidate_calls, 0);
	EXPECT_FALSE(result.ok);
	EXPECT_FALSE(result.used_cpu_fallback);
	EXPECT_EQ(result.diagnostic.status, "rejected");
	EXPECT_EQ(result.diagnostic.reason, "cpu_reference_unavailable");
	EXPECT_TRUE(policy.enabled(sample_key()));
}

TEST(AcceleratorFallback, DiagnosticsJsonIsDeterministic)
{
	cellforge::AcceleratorFallbackPolicy policy;
	cellforge::AcceleratorWorkloadKey key{"rsx.\"first\"\n", "vulkan\\beta"};
	const auto reference = sample_frame(1, 1, 10);
	const auto result = cellforge::execute_with_cpu_fallback<cellforge::Rgba8Snapshot>(
	    policy, key, {}, [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); },
	    [&] { return std::optional<cellforge::Rgba8Snapshot>(reference); }, validating_with({}));

	const std::string expected =
	    "{\"schema\":1,\"status\":\"accelerator\",\"reason\":\"accepted\","
	    "\"workload\":\"rsx.\\\"first\\\"\\n\",\"backend\":\"vulkan\\\\beta\","
	    "\"state\":\"enabled\",\"tolerance\":{\"max_channel_delta\":2,"
	    "\"max_differing_pixels\":1},\"validation\":{\"valid\":true,"
	    "\"differing_pixels\":0,\"worst_delta\":0,\"first_offset\":0},\"dropped\":0}";
	EXPECT_EQ(cellforge::to_accelerator_diagnostic_json(result.diagnostic), expected);
	EXPECT_EQ(policy.diagnostics().size(), 1);
	EXPECT_EQ(cellforge::to_accelerator_diagnostic_json(policy.diagnostics()[0]), expected);

	const std::string text = cellforge::to_accelerator_diagnostic_text(result.diagnostic);
	EXPECT_EQ(text.find("accelerator-fallback-v1 status=accelerator reason=accepted"), 0);
}

TEST(AcceleratorFallback, Rgba8ValidatorAppliesChannelAndPixelBudgets)
{
	const auto reference = sample_frame(2, 2, 20);
	auto candidate = sample_frame(2, 2, 20);
	candidate.rgba8[0] = 22;
	candidate.rgba8[4] = 23;

	cellforge::AcceleratorTolerance tolerance;
	tolerance.max_channel_delta = 2;
	tolerance.max_differing_pixels = 1;
	const auto accepted = cellforge::validate_rgba8(reference, candidate, tolerance);
	EXPECT_TRUE(accepted.valid);
	EXPECT_EQ(accepted.differing_pixels, 1);
	EXPECT_EQ(accepted.worst_delta, 3);
	EXPECT_EQ(accepted.first_offset, 4);

	tolerance.max_differing_pixels = 0;
	const auto rejected = cellforge::validate_rgba8(reference, candidate, tolerance);
	EXPECT_FALSE(rejected.valid);
	EXPECT_EQ(rejected.reason, "output_mismatch");
	EXPECT_EQ(rejected.differing_pixels, 1);
}

TEST(AcceleratorFallback, Rgba8ValidatorRejectsLayoutMismatch)
{
	const auto reference = sample_frame(1, 1, 10);
	const auto wrong_dimensions = sample_frame(2, 1, 10);
	const auto dimensions = cellforge::validate_rgba8(reference, wrong_dimensions, {});
	EXPECT_FALSE(dimensions.valid);
	EXPECT_EQ(dimensions.reason, "dimension_mismatch");

	auto wrong_size = sample_frame(1, 1, 10);
	wrong_size.rgba8.pop_back();
	const auto size = cellforge::validate_rgba8(reference, wrong_size, {});
	EXPECT_FALSE(size.valid);
	EXPECT_EQ(size.reason, "size_mismatch");
}
