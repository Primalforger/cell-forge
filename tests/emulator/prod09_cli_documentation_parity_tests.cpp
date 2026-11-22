#include "../../src/emulator/cli_documentation_parity.h"

#include <gtest/gtest.h>

using namespace cellforge;

TEST(CliDocumentationParity, AcceptsDocumentedCliPaths)
{
	const CliDocumentationParityReport report =
	    evaluate_cli_documentation_parity(make_cli_documentation_evidence());

	EXPECT_TRUE(report.valid);
	EXPECT_EQ(report.decision, CliDocumentationParityDecision::accept_documented_paths);
	EXPECT_TRUE(report.debug_documented);
	EXPECT_TRUE(report.trace_documented);
	EXPECT_TRUE(report.benchmark_documented);
	EXPECT_TRUE(report.validation_documented);
	EXPECT_TRUE(report.backend_selection_documented);
	EXPECT_TRUE(report.cuda_validation_documented);
	EXPECT_FALSE(report.cuda_validation_available);
	EXPECT_EQ(report.cuda_validation_gap, "documented_unavailable");
	EXPECT_EQ(report,
	          evaluate_cli_documentation_parity(make_cli_documentation_evidence()));
	EXPECT_EQ(to_cli_documentation_parity_json(report),
	          to_cli_documentation_parity_json(
	              evaluate_cli_documentation_parity(make_cli_documentation_evidence())));

	CliDocumentationPath path = CliDocumentationPath::debug;
	EXPECT_TRUE(parse_cli_documentation_path("debug", path));
	EXPECT_EQ(path, CliDocumentationPath::debug);
	EXPECT_TRUE(parse_cli_documentation_path("--cuda-validation", path));
	EXPECT_EQ(path, CliDocumentationPath::cuda_validation);
}

TEST(CliDocumentationParity, RejectsInvalidAndUnknownPaths)
{
	CliDocumentationEvidence invalid = make_cli_documentation_evidence();
	invalid.valid = false;
	EXPECT_EQ(evaluate_cli_documentation_parity(invalid).decision,
	          CliDocumentationParityDecision::reject_invalid_evidence);

	CliDocumentationEvidence unknown = make_cli_documentation_evidence();
	unknown.documented_paths.push_back("--not-documented");
	const CliDocumentationParityReport report = evaluate_cli_documentation_parity(unknown);
	EXPECT_EQ(report.decision, CliDocumentationParityDecision::reject_unknown_path);
	ASSERT_EQ(report.unknown_paths.size(), 1u);
	EXPECT_EQ(report.unknown_paths.front(), "--not-documented");
}

TEST(CliDocumentationParity, RejectsMissingDocumentedPath)
{
	CliDocumentationEvidence missing = make_cli_documentation_evidence();
	missing.documented_paths.erase(missing.documented_paths.begin() + 1);
	const CliDocumentationParityReport report = evaluate_cli_documentation_parity(missing);
	EXPECT_EQ(report.decision, CliDocumentationParityDecision::reject_missing_path);
	EXPECT_EQ(report.missing_path, "--trace");
}

TEST(CliDocumentationParity, RejectsMissingCudaValidationPath)
{
	CliDocumentationEvidence missing = make_cli_documentation_evidence();
	missing.documented_paths.pop_back();
	EXPECT_EQ(evaluate_cli_documentation_parity(missing).decision,
	          CliDocumentationParityDecision::reject_cuda_validation_missing);
}

TEST(CliDocumentationParity, RejectsAvailableCudaValidationPath)
{
	CliDocumentationEvidence available = make_cli_documentation_evidence();
	available.cuda_validation_available = true;
	EXPECT_EQ(evaluate_cli_documentation_parity(available).decision,
	          CliDocumentationParityDecision::reject_cuda_validation_available);
}
