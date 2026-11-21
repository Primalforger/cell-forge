#include "backend_selection.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace {

void expect_contains(const std::string& text, const std::string& value)
{
	EXPECT_NE(text.find(value), std::string::npos) << value;
}

cellforge::BackendAvailability available_backends()
{
	return cellforge::BackendAvailability{true, true, true, true};
}

}

TEST(BackendSelection, ParsesCanonicalNamesAndAliases)
{
	const std::vector<std::pair<std::string, cellforge::BackendKind>> cases{
	    {"cpu", cellforge::BackendKind::cpu_interpreter},
	    {"interpreter", cellforge::BackendKind::cpu_interpreter},
	    {"cpu-interpreter", cellforge::BackendKind::cpu_interpreter},
	    {"cpu_interpreter", cellforge::BackendKind::cpu_interpreter},
	    {"jit", cellforge::BackendKind::cpu_jit},
	    {"cpu-jit", cellforge::BackendKind::cpu_jit},
	    {"cpu_jit", cellforge::BackendKind::cpu_jit},
	    {"cuda", cellforge::BackendKind::cuda},
	    {"batched-cuda", cellforge::BackendKind::batched_cuda},
	    {"batched_cuda", cellforge::BackendKind::batched_cuda},
	    {"gpu", cellforge::BackendKind::graphics},
	    {"graphics", cellforge::BackendKind::graphics},
	    {"adaptive", cellforge::BackendKind::adaptive},
	};
	for (const auto& test_case : cases)
	{
		cellforge::BackendKind kind = cellforge::BackendKind::cpu_interpreter;
		std::string error;
		ASSERT_TRUE(cellforge::parse_backend_kind(test_case.first, kind, error)) << test_case.first;
		EXPECT_EQ(kind, test_case.second) << test_case.first;
	}
}

TEST(BackendSelection, RejectsUnknownNames)
{
	cellforge::BackendKind kind = cellforge::BackendKind::cpu_interpreter;
	std::string error;
	EXPECT_FALSE(cellforge::parse_backend_kind("rocm", kind, error));
	EXPECT_EQ(error, "unknown backend 'rocm'");

	cellforge::BackendSelection selection;
	EXPECT_FALSE(cellforge::make_backend_selection("opencl", available_backends(), selection, error));
	EXPECT_EQ(error, "unknown backend 'opencl'");
}

TEST(BackendSelection, KeepsAvailableRequestsUnchanged)
{
	const std::vector<cellforge::BackendKind> kinds{
	    cellforge::BackendKind::cpu_interpreter,
	    cellforge::BackendKind::cpu_jit,
	    cellforge::BackendKind::cuda,
	    cellforge::BackendKind::batched_cuda,
	    cellforge::BackendKind::graphics,
	    cellforge::BackendKind::adaptive,
	};
	for (cellforge::BackendKind kind : kinds)
	{
		const cellforge::BackendSelection selection =
		    cellforge::make_backend_selection(kind, available_backends());
		EXPECT_EQ(selection.requested_kind, kind);
		EXPECT_EQ(selection.selected_kind, kind);
		EXPECT_EQ(selection.requested, cellforge::backend_kind_name(kind));
		EXPECT_EQ(selection.selected, cellforge::backend_kind_name(kind));
		EXPECT_FALSE(selection.fallback);
	}
	const cellforge::BackendSelection adaptive =
	    cellforge::make_backend_selection(cellforge::BackendKind::adaptive, available_backends());
	EXPECT_EQ(adaptive.reason, "runtime_selection_deferred");
	ASSERT_EQ(adaptive.diagnostics.size(), 1u);
}

TEST(BackendSelection, FallsBackToCpuInterpreterWhenUnavailable)
{
	const cellforge::BackendAvailability availability;
	const std::vector<cellforge::BackendKind> kinds{
	    cellforge::BackendKind::cpu_jit,
	    cellforge::BackendKind::cuda,
	    cellforge::BackendKind::batched_cuda,
	    cellforge::BackendKind::graphics,
	};
	for (cellforge::BackendKind kind : kinds)
	{
		const cellforge::BackendSelection selection =
		    cellforge::make_backend_selection(kind, availability);
		EXPECT_EQ(selection.requested_kind, kind);
		EXPECT_EQ(selection.selected_kind, cellforge::BackendKind::cpu_interpreter);
		EXPECT_EQ(selection.selected, "cpu-interpreter");
		EXPECT_TRUE(selection.fallback);
		EXPECT_EQ(selection.reason, "backend_unavailable");
		ASSERT_EQ(selection.diagnostics.size(), 1u);
	}
	const cellforge::BackendSelection interpreter =
	    cellforge::make_backend_selection(cellforge::BackendKind::cpu_interpreter, availability);
	EXPECT_FALSE(interpreter.fallback);
	const cellforge::BackendSelection adaptive =
	    cellforge::make_backend_selection(cellforge::BackendKind::adaptive, availability);
	EXPECT_FALSE(adaptive.fallback);
}

TEST(BackendSelection, ReportJsonIsDeterministicAndAdditive)
{
	cellforge::BackendSelection selection;
	std::string error;
	cellforge::BackendAvailability availability;
	availability.cuda = true;
	ASSERT_TRUE(cellforge::make_backend_selection("cuda", availability, selection, error));
	const std::string first = cellforge::to_backend_selection_json(selection);
	const std::string second = cellforge::to_backend_selection_json(selection);
	EXPECT_EQ(first, second);
	expect_contains(first, "\"schema\":1");
	expect_contains(first, "\"requested\":\"cuda\"");
	expect_contains(first, "\"selected\":\"cuda\"");
	expect_contains(first, "\"fallback\":false");
	expect_contains(first, "\"reason\":\"requested_backend_available\"");
	expect_contains(first, "\"diagnostics\":[]");

	availability = cellforge::BackendAvailability{};
	ASSERT_TRUE(cellforge::make_backend_selection("batched_cuda", availability, selection, error));
	const std::string fallback = cellforge::to_backend_selection_json(selection);
	expect_contains(fallback, "\"requested\":\"batched-cuda\"");
	expect_contains(fallback, "\"selected\":\"cpu-interpreter\"");
	expect_contains(fallback, "\"fallback\":true");
	expect_contains(fallback, "\"reason\":\"backend_unavailable\"");
	expect_contains(fallback, "requested backend batched-cuda unavailable");
}
