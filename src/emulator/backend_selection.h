#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "accelerator_fallback.h"

namespace cellforge {

enum class BackendKind : std::uint8_t
{
	cpu_interpreter,
	cpu_jit,
	cuda,
	batched_cuda,
	graphics,
	adaptive,
};

struct BackendAvailability
{
	bool cpu_jit = false;
	bool cuda = false;
	bool batched_cuda = false;
	bool graphics = false;
};

struct BackendSelection
{
	BackendKind requested_kind = BackendKind::cpu_interpreter;
	std::string requested = "cpu-interpreter";
	BackendKind selected_kind = BackendKind::cpu_interpreter;
	std::string selected = "cpu-interpreter";
	bool fallback = false;
	std::string reason = "requested_backend_available";
	std::vector<std::string> diagnostics;
};

inline const char* backend_kind_name(BackendKind kind)
{
	switch (kind)
	{
	case BackendKind::cpu_interpreter: return "cpu-interpreter";
	case BackendKind::cpu_jit: return "cpu-jit";
	case BackendKind::cuda: return "cuda";
	case BackendKind::batched_cuda: return "batched-cuda";
	case BackendKind::graphics: return "graphics";
	case BackendKind::adaptive: return "adaptive";
	}
	return "cpu-interpreter";
}

inline bool parse_backend_kind(std::string_view text, BackendKind& kind, std::string& error)
{
	const std::string value(text);
	if (value == "cpu" || value == "interpreter" || value == "cpu-interpreter" ||
	    value == "cpu_interpreter")
	{
		kind = BackendKind::cpu_interpreter;
	}
	else if (value == "jit" || value == "cpu-jit" || value == "cpu_jit")
	{
		kind = BackendKind::cpu_jit;
	}
	else if (value == "cuda")
	{
		kind = BackendKind::cuda;
	}
	else if (value == "batched-cuda" || value == "batched_cuda")
	{
		kind = BackendKind::batched_cuda;
	}
	else if (value == "gpu" || value == "graphics")
	{
		kind = BackendKind::graphics;
	}
	else if (value == "adaptive")
	{
		kind = BackendKind::adaptive;
	}
	else
	{
		error = "unknown backend '" + value + "'";
		return false;
	}
	return true;
}

inline bool backend_kind_available(BackendKind kind, const BackendAvailability& availability)
{
	switch (kind)
	{
	case BackendKind::cpu_interpreter:
	case BackendKind::adaptive:
		return true;
	case BackendKind::cpu_jit:
		return availability.cpu_jit;
	case BackendKind::cuda:
		return availability.cuda;
	case BackendKind::batched_cuda:
		return availability.batched_cuda;
	case BackendKind::graphics:
		return availability.graphics;
	}
	return false;
}

inline BackendSelection make_backend_selection(BackendKind requested,
                                               const BackendAvailability& availability)
{
	BackendSelection selection;
	selection.requested_kind = requested;
	selection.requested = backend_kind_name(requested);
	selection.selected_kind = requested;
	selection.selected = backend_kind_name(requested);

	if (requested == BackendKind::adaptive)
	{
		selection.reason = "runtime_selection_deferred";
		selection.diagnostics.push_back("adaptive backend selection is deferred to runtime evidence");
		return selection;
	}

	if (backend_kind_available(requested, availability))
	{
		selection.reason = "requested_backend_available";
		return selection;
	}

	selection.selected_kind = BackendKind::cpu_interpreter;
	selection.selected = backend_kind_name(BackendKind::cpu_interpreter);
	selection.fallback = true;
	selection.reason = "backend_unavailable";
	selection.diagnostics.push_back(std::string("requested backend ") + selection.requested +
	                                " unavailable; selected " + selection.selected);
	return selection;
}

inline bool make_backend_selection(std::string_view requested_text,
                                   const BackendAvailability& availability,
                                   BackendSelection& selection,
                                   std::string& error)
{
	BackendKind requested = BackendKind::cpu_interpreter;
	if (!parse_backend_kind(requested_text, requested, error))
	{
		return false;
	}
	selection = make_backend_selection(requested, availability);
	return true;
}

inline std::string to_backend_selection_json(const BackendSelection& selection)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"requested\":\""
	    << accelerator_json_escape(selection.requested)
	    << "\",\"selected\":\"" << accelerator_json_escape(selection.selected)
	    << "\",\"fallback\":" << (selection.fallback ? "true" : "false")
	    << ",\"reason\":\"" << accelerator_json_escape(selection.reason)
	    << "\",\"diagnostics\":[";
	for (std::size_t i = 0; i < selection.diagnostics.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << accelerator_json_escape(selection.diagnostics[i]) << '"';
	}
	out << "]}";
	return out.str();
}

}
