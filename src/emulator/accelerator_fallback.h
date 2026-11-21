#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace cellforge {

struct AcceleratorWorkloadKey
{
	std::string workload;
	std::string backend;
};

inline bool operator==(const AcceleratorWorkloadKey& left, const AcceleratorWorkloadKey& right)
{
	return left.workload == right.workload && left.backend == right.backend;
}

enum class AcceleratorState : std::uint8_t
{
	enabled,
	disabled,
};

enum class AcceleratorOutcome : std::uint8_t
{
	accelerator,
	cpu_fallback,
	disabled_cpu_fallback,
	rejected,
};

struct AcceleratorTolerance
{
	int max_channel_delta = 2;
	std::size_t max_differing_pixels = 1;
};

struct AcceleratorValidation
{
	bool valid = false;
	std::string reason;
	std::size_t differing_pixels = 0;
	int worst_delta = 0;
	std::size_t first_offset = 0;
};

struct AcceleratorDiagnostic
{
	int schema = 1;
	AcceleratorOutcome outcome = AcceleratorOutcome::rejected;
	std::string status;
	std::string reason;
	std::string workload;
	std::string backend;
	AcceleratorState state = AcceleratorState::enabled;
	AcceleratorTolerance tolerance;
	AcceleratorValidation validation;
	std::size_t dropped = 0;
};

struct Rgba8Snapshot
{
	std::uint32_t width = 0;
	std::uint32_t height = 0;
	std::vector<std::uint8_t> rgba8;
};

template <typename Output>
struct AcceleratorRunResult
{
	bool ok = false;
	bool used_accelerator = false;
	bool used_cpu_fallback = false;
	Output output;
	AcceleratorDiagnostic diagnostic;
};

constexpr std::size_t kAcceleratorDiagnosticCapacity = 64;

inline const char* accelerator_state_name(AcceleratorState state)
{
	return state == AcceleratorState::disabled ? "disabled" : "enabled";
}

inline const char* accelerator_outcome_name(AcceleratorOutcome outcome)
{
	switch (outcome)
	{
	case AcceleratorOutcome::accelerator: return "accelerator";
	case AcceleratorOutcome::cpu_fallback: return "cpu_fallback";
	case AcceleratorOutcome::disabled_cpu_fallback: return "cpu_fallback";
	case AcceleratorOutcome::rejected: return "rejected";
	}
	return "rejected";
}

inline AcceleratorValidation validate_rgba8(const Rgba8Snapshot& reference,
                                            const Rgba8Snapshot& candidate,
                                            const AcceleratorTolerance& tolerance)
{
	AcceleratorValidation result;
	if (reference.width != candidate.width || reference.height != candidate.height)
	{
		result.reason = "dimension_mismatch";
		return result;
	}
	const std::size_t expected =
	    static_cast<std::size_t>(reference.width) * static_cast<std::size_t>(reference.height) * 4;
	if (reference.rgba8.size() != expected || candidate.rgba8.size() != expected)
	{
		result.reason = "size_mismatch";
		return result;
	}
	const std::size_t unset = std::numeric_limits<std::size_t>::max();
	bool found_first_offset = false;
	for (std::size_t offset = 0; offset < expected; offset += 4)
	{
		int pixel_delta = 0;
		std::size_t first_byte = unset;
		for (std::size_t channel = 0; channel < 4; ++channel)
		{
			const int left = static_cast<int>(reference.rgba8[offset + channel]);
			const int right = static_cast<int>(candidate.rgba8[offset + channel]);
			const int delta = left > right ? left - right : right - left;
			if (delta > tolerance.max_channel_delta && first_byte == unset)
			{
				first_byte = offset + channel;
			}
			pixel_delta = std::max(pixel_delta, delta);
		}
		result.worst_delta = std::max(result.worst_delta, pixel_delta);
		if (pixel_delta > tolerance.max_channel_delta)
		{
			++result.differing_pixels;
			if (!found_first_offset)
			{
				result.first_offset = first_byte;
				found_first_offset = true;
			}
		}
	}
	if (result.differing_pixels > tolerance.max_differing_pixels)
	{
		result.reason = "output_mismatch";
		return result;
	}
	result.valid = true;
	return result;
}

inline std::string accelerator_json_escape(const std::string& value)
{
	std::string out;
	for (unsigned char c : value)
	{
		switch (c)
		{
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20)
			{
				char buffer[7];
				std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
				out += buffer;
			}
			else
			{
				out += static_cast<char>(c);
			}
		}
	}
	return out;
}

inline std::string to_accelerator_diagnostic_json(const AcceleratorDiagnostic& diagnostic)
{
	std::ostringstream out;
	out << "{\"schema\":" << diagnostic.schema
	    << ",\"status\":\"" << accelerator_json_escape(diagnostic.status)
	    << "\",\"reason\":\"" << accelerator_json_escape(diagnostic.reason)
	    << "\",\"workload\":\"" << accelerator_json_escape(diagnostic.workload)
	    << "\",\"backend\":\"" << accelerator_json_escape(diagnostic.backend)
	    << "\",\"state\":\"" << accelerator_state_name(diagnostic.state)
	    << "\",\"tolerance\":{\"max_channel_delta\":"
	    << diagnostic.tolerance.max_channel_delta
	    << ",\"max_differing_pixels\":" << diagnostic.tolerance.max_differing_pixels
	    << "},\"validation\":{\"valid\":" << (diagnostic.validation.valid ? "true" : "false")
	    << ",\"differing_pixels\":" << diagnostic.validation.differing_pixels
	    << ",\"worst_delta\":" << diagnostic.validation.worst_delta
	    << ",\"first_offset\":" << diagnostic.validation.first_offset
	    << "},\"dropped\":" << diagnostic.dropped << '}';
	return out.str();
}

inline std::string to_accelerator_diagnostic_text(const AcceleratorDiagnostic& diagnostic)
{
	std::ostringstream out;
	out << "accelerator-fallback-v1 status=" << diagnostic.status
	    << " reason=" << diagnostic.reason
	    << " workload=" << diagnostic.workload
	    << " backend=" << diagnostic.backend
	    << " state=" << accelerator_state_name(diagnostic.state)
	    << " differing_pixels=" << diagnostic.validation.differing_pixels
	    << " worst_delta=" << diagnostic.validation.worst_delta
	    << " first_offset=" << diagnostic.validation.first_offset
	    << " dropped=" << diagnostic.dropped;
	return out.str();
}

class AcceleratorFallbackPolicy
{
public:
	bool enabled(const AcceleratorWorkloadKey& key) const
	{
		return std::find(disabled_.begin(), disabled_.end(), key) == disabled_.end();
	}

	void disable(const AcceleratorWorkloadKey& key)
	{
		if (enabled(key))
		{
			disabled_.push_back(key);
		}
	}

	void reset()
	{
		disabled_.clear();
		clear_diagnostics();
	}

	void append_diagnostic(AcceleratorDiagnostic diagnostic)
	{
		diagnostic.dropped = dropped_diagnostics_;
		if (diagnostics_.size() < kAcceleratorDiagnosticCapacity)
		{
			diagnostics_.push_back(diagnostic);
		}
		else
		{
			++dropped_diagnostics_;
		}
	}

	const std::vector<AcceleratorDiagnostic>& diagnostics() const
	{
		return diagnostics_;
	}

	std::size_t dropped_diagnostics() const
	{
		return dropped_diagnostics_;
	}

	void clear_diagnostics()
	{
		diagnostics_.clear();
		dropped_diagnostics_ = 0;
	}

private:
	std::vector<AcceleratorWorkloadKey> disabled_;
	std::vector<AcceleratorDiagnostic> diagnostics_;
	std::size_t dropped_diagnostics_ = 0;
};

template <typename Output, typename ReferenceFn, typename AcceleratorFn, typename ValidatorFn>
AcceleratorRunResult<Output> execute_with_cpu_fallback(
    AcceleratorFallbackPolicy& policy,
    const AcceleratorWorkloadKey& key,
    const AcceleratorTolerance& tolerance,
    ReferenceFn&& reference,
    AcceleratorFn&& accelerator,
    ValidatorFn&& validate)
{
	AcceleratorRunResult<Output> result;
	const AcceleratorState initial_state =
	    policy.enabled(key) ? AcceleratorState::enabled : AcceleratorState::disabled;

	const auto record = [&](AcceleratorOutcome outcome, const std::string& reason,
	                        const AcceleratorValidation& validation, AcceleratorState state) {
		result.diagnostic.schema = 1;
		result.diagnostic.outcome = outcome;
		result.diagnostic.status = accelerator_outcome_name(outcome);
		result.diagnostic.reason = reason;
		result.diagnostic.workload = key.workload;
		result.diagnostic.backend = key.backend;
		result.diagnostic.state = state;
		result.diagnostic.tolerance = tolerance;
		result.diagnostic.validation = validation;
		policy.append_diagnostic(result.diagnostic);
	};

	const std::optional<Output> cpu_output = std::forward<ReferenceFn>(reference)();
	if (!cpu_output)
	{
		record(AcceleratorOutcome::rejected, "cpu_reference_unavailable",
		       AcceleratorValidation{}, initial_state);
		return result;
	}

	if (!policy.enabled(key))
	{
		result.ok = true;
		result.used_cpu_fallback = true;
		result.output = *cpu_output;
		record(AcceleratorOutcome::disabled_cpu_fallback, "disabled_workload_backend",
		       AcceleratorValidation{}, AcceleratorState::disabled);
		return result;
	}

	const std::optional<Output> candidate = std::forward<AcceleratorFn>(accelerator)();
	if (!candidate)
	{
		result.ok = true;
		result.used_cpu_fallback = true;
		result.output = *cpu_output;
		record(AcceleratorOutcome::cpu_fallback, "accelerator_unavailable",
		       AcceleratorValidation{}, AcceleratorState::enabled);
		return result;
	}

	const AcceleratorValidation validation = std::forward<ValidatorFn>(validate)(*cpu_output, *candidate);
	if (!validation.valid)
	{
		policy.disable(key);
		result.ok = true;
		result.used_cpu_fallback = true;
		result.output = *cpu_output;
		const std::string reason = validation.reason.empty() ? "output_mismatch" : validation.reason;
		record(AcceleratorOutcome::cpu_fallback, reason, validation, AcceleratorState::disabled);
		return result;
	}

	result.ok = true;
	result.used_accelerator = true;
	result.output = *candidate;
	record(AcceleratorOutcome::accelerator, "accepted", validation, AcceleratorState::enabled);
	return result;
}

}
