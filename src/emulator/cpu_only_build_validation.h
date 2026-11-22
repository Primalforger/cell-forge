#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>

#include "../accelerator/adapter/execution_adapter.h"
#include "../accelerator/adapter/workload_execution_interface.h"
#include "../accelerator/cuda/cuda_adapter_stub.h"
#include "backend_selection.h"

namespace cellforge {

enum class CpuOnlyBuildDecision : std::uint8_t
{
	reject_invalid_evidence,
	reject_cpu_adapter_missing,
	reject_cpu_adapter_unavailable,
	reject_cuda_gap_missing,
	reject_cpu_selection,
	reject_cuda_fallback,
	accept_cpu_only,
};

struct CpuOnlyBuildEvidence
{
	bool valid = false;
	ExecutionAdapterRegistry adapters{};
	BackendAvailability availability{};
};

struct CpuOnlyBuildReport
{
	bool valid = false;
	CpuOnlyBuildDecision decision = CpuOnlyBuildDecision::reject_invalid_evidence;
	bool modular_seams_preserved = false;
	bool cpu_adapter_available = false;
	bool cuda_adapter_available = false;
	bool cuda_build_enabled = false;
	std::string cuda_gap;
	std::string cpu_selection;
	std::string cpu_jit_selection;
	std::string cuda_selection;
	std::string batched_cuda_selection;
	bool cpu_fallback_preserved = false;
};

inline bool operator==(const CpuOnlyBuildReport& lhs, const CpuOnlyBuildReport& rhs)
{
	return lhs.valid == rhs.valid && lhs.decision == rhs.decision &&
	       lhs.modular_seams_preserved == rhs.modular_seams_preserved &&
	       lhs.cpu_adapter_available == rhs.cpu_adapter_available &&
	       lhs.cuda_adapter_available == rhs.cuda_adapter_available &&
	       lhs.cuda_build_enabled == rhs.cuda_build_enabled && lhs.cuda_gap == rhs.cuda_gap &&
	       lhs.cpu_selection == rhs.cpu_selection &&
	       lhs.cpu_jit_selection == rhs.cpu_jit_selection &&
	       lhs.cuda_selection == rhs.cuda_selection &&
	       lhs.batched_cuda_selection == rhs.batched_cuda_selection &&
	       lhs.cpu_fallback_preserved == rhs.cpu_fallback_preserved;
}

inline std::string_view cpu_only_build_decision_name(CpuOnlyBuildDecision decision)
{
	switch (decision)
	{
	case CpuOnlyBuildDecision::reject_invalid_evidence:
		return "reject_invalid_evidence";
	case CpuOnlyBuildDecision::reject_cpu_adapter_missing:
		return "reject_cpu_adapter_missing";
	case CpuOnlyBuildDecision::reject_cpu_adapter_unavailable:
		return "reject_cpu_adapter_unavailable";
	case CpuOnlyBuildDecision::reject_cuda_gap_missing:
		return "reject_cuda_gap_missing";
	case CpuOnlyBuildDecision::reject_cpu_selection:
		return "reject_cpu_selection";
	case CpuOnlyBuildDecision::reject_cuda_fallback:
		return "reject_cuda_fallback";
	case CpuOnlyBuildDecision::accept_cpu_only:
		return "accept_cpu_only";
	}
	return "unknown";
}

inline bool cpu_only_build_modular_seams_preserved()
{
	static_assert(std::is_abstract_v<WorkloadExecutionAdapter>,
	              "workload execution must remain an interface seam");
	static_assert(!std::is_base_of_v<ExecutionAdapter, WorkloadExecutionAdapter>,
	              "workload execution must remain separate from adapter availability");
	return true;
}

inline CpuOnlyBuildEvidence make_cpu_only_build_evidence()
{
	CpuOnlyBuildEvidence evidence;
	evidence.adapters = make_cpu_execution_adapter_registry();
	register_cuda_adapter_stub(evidence.adapters);
	evidence.availability.cpu_jit = true;
	evidence.availability.cuda = false;
	evidence.availability.batched_cuda = false;
	evidence.availability.graphics = false;
	evidence.valid = true;
	return evidence;
}

inline bool cpu_only_build_evidence_valid(const CpuOnlyBuildEvidence& evidence)
{
	return evidence.valid && cpu_only_build_modular_seams_preserved();
}

inline CpuOnlyBuildReport cpu_only_build_rejection(CpuOnlyBuildDecision decision)
{
	CpuOnlyBuildReport report;
	report.decision = decision;
	report.modular_seams_preserved = cpu_only_build_modular_seams_preserved();
	report.cuda_build_enabled = CELLFORGE_BUILD_CUDA != 0;
	return report;
}

inline CpuOnlyBuildReport evaluate_cpu_only_build(const CpuOnlyBuildEvidence& evidence)
{
	if (!cpu_only_build_evidence_valid(evidence))
	{
		return cpu_only_build_rejection(CpuOnlyBuildDecision::reject_invalid_evidence);
	}

	const ExecutionAdapterDescriptor* cpu = evidence.adapters.find("cpu");
	if (cpu == nullptr)
	{
		return cpu_only_build_rejection(CpuOnlyBuildDecision::reject_cpu_adapter_missing);
	}
	if (cpu->state != ExecutionAdapterState::available)
	{
		return cpu_only_build_rejection(CpuOnlyBuildDecision::reject_cpu_adapter_unavailable);
	}

	const ExecutionAdapterDescriptor* cuda = evidence.adapters.find("cuda");
	if (cuda == nullptr || cuda->state == ExecutionAdapterState::available ||
	    cuda->reason.empty())
	{
		return cpu_only_build_rejection(CpuOnlyBuildDecision::reject_cuda_gap_missing);
	}

	const BackendSelection interpreter =
	    make_backend_selection(BackendKind::cpu_interpreter, evidence.availability);
	const BackendSelection jit = make_backend_selection(BackendKind::cpu_jit, evidence.availability);
	const BackendSelection cuda_fallback =
	    make_backend_selection(BackendKind::cuda, evidence.availability);
	const BackendSelection batched_fallback =
	    make_backend_selection(BackendKind::batched_cuda, evidence.availability);
	if (!evidence.availability.cpu_jit || interpreter.fallback || jit.fallback ||
	    interpreter.selected_kind != BackendKind::cpu_interpreter ||
	    jit.selected_kind != BackendKind::cpu_jit)
	{
		return cpu_only_build_rejection(CpuOnlyBuildDecision::reject_cpu_selection);
	}
	if (!cuda_fallback.fallback || !batched_fallback.fallback ||
	    cuda_fallback.selected_kind != BackendKind::cpu_interpreter ||
	    batched_fallback.selected_kind != BackendKind::cpu_interpreter)
	{
		return cpu_only_build_rejection(CpuOnlyBuildDecision::reject_cuda_fallback);
	}

	CpuOnlyBuildReport report;
	report.valid = true;
	report.decision = CpuOnlyBuildDecision::accept_cpu_only;
	report.modular_seams_preserved = true;
	report.cpu_adapter_available = true;
	report.cuda_adapter_available = false;
	report.cuda_build_enabled = CELLFORGE_BUILD_CUDA != 0;
	report.cuda_gap = cuda->reason;
	report.cpu_selection = backend_kind_name(interpreter.selected_kind);
	report.cpu_jit_selection = backend_kind_name(jit.selected_kind);
	report.cuda_selection = backend_kind_name(cuda_fallback.selected_kind);
	report.batched_cuda_selection = backend_kind_name(batched_fallback.selected_kind);
	report.cpu_fallback_preserved = true;
	return report;
}

inline std::string cpu_only_build_json_escape(std::string_view value)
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

inline std::string to_cpu_only_build_json(const CpuOnlyBuildReport& report)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"decision\":\""
	    << cpu_only_build_json_escape(cpu_only_build_decision_name(report.decision))
	    << "\",\"modular_seams_preserved\":" << (report.modular_seams_preserved ? "true" : "false")
	    << ",\"cpu_adapter_available\":" << (report.cpu_adapter_available ? "true" : "false")
	    << ",\"cuda_adapter_available\":" << (report.cuda_adapter_available ? "true" : "false")
	    << ",\"cuda_build_enabled\":" << (report.cuda_build_enabled ? "true" : "false")
	    << ",\"cuda_gap\":\"" << cpu_only_build_json_escape(report.cuda_gap)
	    << "\",\"cpu_selection\":\"" << cpu_only_build_json_escape(report.cpu_selection)
	    << "\",\"cpu_jit_selection\":\"" << cpu_only_build_json_escape(report.cpu_jit_selection)
	    << "\",\"cuda_selection\":\"" << cpu_only_build_json_escape(report.cuda_selection)
	    << "\",\"batched_cuda_selection\":\""
	    << cpu_only_build_json_escape(report.batched_cuda_selection)
	    << "\",\"cpu_fallback_preserved\":"
	    << (report.cpu_fallback_preserved ? "true" : "false") << "}";
	return out.str();
}

}
