#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge {

enum class CliDocumentationPath : std::uint8_t
{
	debug,
	trace,
	benchmark,
	validation,
	backend_selection,
	cuda_validation,
};

inline constexpr std::size_t kCliDocumentationPathCount = 6;

enum class CliDocumentationParityDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_unknown_path,
	reject_missing_path,
	reject_cuda_validation_missing,
	reject_cuda_validation_available,
	accept_documented_paths,
};

struct CliDocumentationEvidence
{
	bool valid = false;
	std::vector<std::string> documented_paths{};
	bool cuda_validation_available = false;
};

struct CliDocumentationParityReport
{
	bool valid = false;
	CliDocumentationParityDecision decision = CliDocumentationParityDecision::reject_invalid_evidence;
	bool debug_documented = false;
	bool trace_documented = false;
	bool benchmark_documented = false;
	bool validation_documented = false;
	bool backend_selection_documented = false;
	bool cuda_validation_documented = false;
	bool cuda_validation_available = false;
	std::string cuda_validation_gap;
	std::string missing_path;
	std::vector<std::string> unknown_paths{};
};

inline bool operator==(const CliDocumentationParityReport& lhs,
                       const CliDocumentationParityReport& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.debug_documented == rhs.debug_documented &&
	       lhs.trace_documented == rhs.trace_documented &&
	       lhs.benchmark_documented == rhs.benchmark_documented &&
	       lhs.validation_documented == rhs.validation_documented &&
	       lhs.backend_selection_documented == rhs.backend_selection_documented &&
	       lhs.cuda_validation_documented == rhs.cuda_validation_documented &&
	       lhs.cuda_validation_available == rhs.cuda_validation_available &&
	       lhs.cuda_validation_gap == rhs.cuda_validation_gap &&
	       lhs.missing_path == rhs.missing_path && lhs.unknown_paths == rhs.unknown_paths;
}

inline std::string_view cli_documentation_parity_decision_name(
    CliDocumentationParityDecision decision)
{
	switch (decision)
	{
	case CliDocumentationParityDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case CliDocumentationParityDecision::reject_unknown_path:
		return "reject_unknown_path";
	case CliDocumentationParityDecision::reject_missing_path:
		return "reject_missing_path";
	case CliDocumentationParityDecision::reject_cuda_validation_missing:
		return "reject_cuda_validation_missing";
	case CliDocumentationParityDecision::reject_cuda_validation_available:
		return "reject_cuda_validation_available";
	case CliDocumentationParityDecision::accept_documented_paths:
		return "accept_documented_paths";
	}
	return "unknown";
}

inline std::string_view cli_documentation_path_name(CliDocumentationPath path)
{
	switch (path)
	{
	case CliDocumentationPath::debug:
		return "--debug";
	case CliDocumentationPath::trace:
		return "--trace";
	case CliDocumentationPath::benchmark:
		return "--benchmark";
	case CliDocumentationPath::validation:
		return "--validate";
	case CliDocumentationPath::backend_selection:
		return "--backend";
	case CliDocumentationPath::cuda_validation:
		return "--cuda-validation";
	}
	return "unknown";
}

inline bool parse_cli_documentation_path(std::string_view text, CliDocumentationPath& path)
{
	if (text == "debug" || text == "--debug")
	{
		path = CliDocumentationPath::debug;
	}
	else if (text == "trace" || text == "--trace")
	{
		path = CliDocumentationPath::trace;
	}
	else if (text == "benchmark" || text == "--benchmark")
	{
		path = CliDocumentationPath::benchmark;
	}
	else if (text == "validation" || text == "--validate")
	{
		path = CliDocumentationPath::validation;
	}
	else if (text == "backend" || text == "--backend")
	{
		path = CliDocumentationPath::backend_selection;
	}
	else if (text == "cuda-validation" || text == "--cuda-validation")
	{
		path = CliDocumentationPath::cuda_validation;
	}
	else
	{
		return false;
	}
	return true;
}

inline CliDocumentationEvidence make_cli_documentation_evidence()
{
	CliDocumentationEvidence evidence;
	evidence.documented_paths = {
		"--debug",
		"--trace",
		"--benchmark",
		"--validate",
		"--backend",
		"--cuda-validation",
	};
	evidence.cuda_validation_available = false;
	evidence.valid = true;
	return evidence;
}

inline CliDocumentationParityReport cli_documentation_rejection(
    CliDocumentationParityDecision decision)
{
	CliDocumentationParityReport report;
	report.decision = decision;
	return report;
}

inline CliDocumentationParityReport evaluate_cli_documentation_parity(
    const CliDocumentationEvidence& evidence)
{
	if (!evidence.valid)
	{
		return cli_documentation_rejection(CliDocumentationParityDecision::reject_invalid_evidence);
	}

	std::array<bool, kCliDocumentationPathCount> seen{};
	std::vector<std::string> unknown_paths;
	for (const std::string& text : evidence.documented_paths)
	{
		CliDocumentationPath path = CliDocumentationPath::debug;
		if (!parse_cli_documentation_path(text, path))
		{
			unknown_paths.push_back(text);
			continue;
		}
		seen[static_cast<std::size_t>(path)] = true;
	}
	if (!unknown_paths.empty())
	{
		CliDocumentationParityReport report =
		    cli_documentation_rejection(CliDocumentationParityDecision::reject_unknown_path);
		report.unknown_paths = unknown_paths;
		return report;
	}

	if (!seen[static_cast<std::size_t>(CliDocumentationPath::cuda_validation)])
	{
		return cli_documentation_rejection(
		    CliDocumentationParityDecision::reject_cuda_validation_missing);
	}
	for (std::size_t i = 0; i < kCliDocumentationPathCount; ++i)
	{
		if (!seen[i])
		{
			CliDocumentationParityReport report =
			    cli_documentation_rejection(CliDocumentationParityDecision::reject_missing_path);
			report.missing_path = std::string(
			    cli_documentation_path_name(static_cast<CliDocumentationPath>(i)));
			return report;
		}
	}
	if (evidence.cuda_validation_available)
	{
		return cli_documentation_rejection(
		    CliDocumentationParityDecision::reject_cuda_validation_available);
	}

	CliDocumentationParityReport report;
	report.valid = true;
	report.decision = CliDocumentationParityDecision::accept_documented_paths;
	report.debug_documented = true;
	report.trace_documented = true;
	report.benchmark_documented = true;
	report.validation_documented = true;
	report.backend_selection_documented = true;
	report.cuda_validation_documented = true;
	report.cuda_validation_available = false;
	report.cuda_validation_gap = "documented_unavailable";
	return report;
}

inline std::string cli_documentation_json_escape(std::string_view value)
{
	std::string escaped;
	for (const char ch : value)
	{
		switch (ch)
		{
		case '\\': escaped += "\\\\"; break;
		case '"': escaped += "\\\""; break;
		case '\b': escaped += "\\b"; break;
		case '\f': escaped += "\\f"; break;
		case '\n': escaped += "\\n"; break;
		case '\r': escaped += "\\r"; break;
		case '\t': escaped += "\\t"; break;
		default:
			if (static_cast<unsigned char>(ch) < 0x20)
			{
				static constexpr char kHex[] = "0123456789abcdef";
				escaped += "\\u00";
				escaped += kHex[(static_cast<unsigned char>(ch) >> 4) & 0x0f];
				escaped += kHex[static_cast<unsigned char>(ch) & 0x0f];
			}
			else
			{
				escaped += ch;
			}
			break;
		}
	}
	return escaped;
}

inline std::string to_cli_documentation_parity_json(const CliDocumentationParityReport& report)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"decision\":\""
	    << cli_documentation_json_escape(
	           cli_documentation_parity_decision_name(report.decision))
	    << "\",\"debug_documented\":" << (report.debug_documented ? "true" : "false")
	    << ",\"trace_documented\":" << (report.trace_documented ? "true" : "false")
	    << ",\"benchmark_documented\":" << (report.benchmark_documented ? "true" : "false")
	    << ",\"validation_documented\":" << (report.validation_documented ? "true" : "false")
	    << ",\"backend_selection_documented\":"
	    << (report.backend_selection_documented ? "true" : "false")
	    << ",\"cuda_validation_documented\":"
	    << (report.cuda_validation_documented ? "true" : "false")
	    << ",\"cuda_validation_available\":"
	    << (report.cuda_validation_available ? "true" : "false")
	    << ",\"cuda_validation_gap\":\"" << cli_documentation_json_escape(report.cuda_validation_gap)
	    << "\",\"missing_path\":\"" << cli_documentation_json_escape(report.missing_path)
	    << "\",\"unknown_paths\":[";
	for (std::size_t i = 0; i < report.unknown_paths.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << cli_documentation_json_escape(report.unknown_paths[i]) << '"';
	}
	out << "]}";
	return out.str();
}

}
