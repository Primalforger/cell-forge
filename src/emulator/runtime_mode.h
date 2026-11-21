#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../accelerator/adapter/execution_adapter.h"

#include "accelerator_fallback.h"

#ifndef CELLFORGE_BUILD_TYPE
#define CELLFORGE_BUILD_TYPE "unknown"
#endif
#ifndef CELLFORGE_BUILD_CUDA
#define CELLFORGE_BUILD_CUDA 0
#endif
#ifndef CELLFORGE_BUILD_LLVM
#define CELLFORGE_BUILD_LLVM 0
#endif
#ifndef CELLFORGE_BUILD_VULKAN
#define CELLFORGE_BUILD_VULKAN 0
#endif

namespace cellforge {

enum class RuntimeMode : std::uint8_t
{
	normal,
	debug,
	trace,
	validation,
	deterministic,
	benchmark,
	gpu_validation,
};

struct RuntimeBuildInfo
{
	std::string type = CELLFORGE_BUILD_TYPE;
	bool cuda = CELLFORGE_BUILD_CUDA != 0;
	bool llvm = CELLFORGE_BUILD_LLVM != 0;
	bool vulkan = CELLFORGE_BUILD_VULKAN != 0;
};

struct RuntimeModeConfig
{
	RuntimeMode selected = RuntimeMode::normal;
	std::string backend = "cpu";
	std::vector<std::string> effective_modes;
	bool debug = false;
	bool trace = false;
	bool validation = false;
	bool deterministic = false;
	bool benchmark = false;
	bool gpu_validation = false;
	RuntimeBuildInfo build;
	std::vector<AcceleratorDiagnostic> diagnostics;
};

inline const char* runtime_mode_name(RuntimeMode mode)
{
	switch (mode)
	{
	case RuntimeMode::normal: return "normal";
	case RuntimeMode::debug: return "debug";
	case RuntimeMode::trace: return "trace";
	case RuntimeMode::validation: return "validation";
	case RuntimeMode::deterministic: return "deterministic";
	case RuntimeMode::benchmark: return "benchmark";
	case RuntimeMode::gpu_validation: return "gpu-validation";
	}
	return "normal";
}

inline bool parse_runtime_mode(std::string_view text, RuntimeMode& mode, std::string& error)
{
	const std::string value(text);
	if (value == "normal") mode = RuntimeMode::normal;
	else if (value == "debug") mode = RuntimeMode::debug;
	else if (value == "trace") mode = RuntimeMode::trace;
	else if (value == "validation" || value == "validate") mode = RuntimeMode::validation;
	else if (value == "deterministic") mode = RuntimeMode::deterministic;
	else if (value == "benchmark") mode = RuntimeMode::benchmark;
	else if (value == "gpu-validation" || value == "validate-gpu" ||
	         value == "gpu_validate" || value == "gpu_validation") {
		mode = RuntimeMode::gpu_validation;
	} else {
		error = "unknown runtime mode '" + value + "'";
		return false;
	}
	return true;
}

inline bool parse_runtime_backend(std::string_view text, std::string& backend, std::string& error)
{
	const std::string value(text);
	if (value != "cpu" && value != "cuda" && value != "adaptive") {
		error = "unknown execution backend '" + value + "'";
		return false;
	}
	backend = value;
	return true;
}

inline bool runtime_backend_available(const std::string& backend,
                                      const ExecutionAdapterRegistry& adapters)
{
	const ExecutionAdapterDescriptor* descriptor = adapters.find(backend);
	return descriptor != nullptr &&
	       descriptor->state == ExecutionAdapterState::available;
}

inline bool runtime_backend_available(const std::string& backend)
{
	return runtime_backend_available(backend, make_cpu_execution_adapter_registry());
}

inline RuntimeModeConfig make_runtime_mode_config(RuntimeMode mode,
                                                  const std::string& backend,
                                                  const RuntimeBuildInfo& build = RuntimeBuildInfo{})
{
	RuntimeModeConfig config;
	config.selected = mode;
	config.backend = backend;
	config.build = build;
	config.effective_modes.push_back(runtime_mode_name(mode));
	switch (mode)
	{
	case RuntimeMode::debug:
		config.debug = true;
		break;
	case RuntimeMode::trace:
		config.trace = true;
		break;
	case RuntimeMode::validation:
		config.validation = true;
		config.deterministic = true;
		config.effective_modes.push_back(runtime_mode_name(RuntimeMode::deterministic));
		break;
	case RuntimeMode::deterministic:
		config.deterministic = true;
		break;
	case RuntimeMode::benchmark:
		config.benchmark = true;
		config.deterministic = true;
		config.effective_modes.push_back(runtime_mode_name(RuntimeMode::deterministic));
		break;
	case RuntimeMode::gpu_validation:
		config.gpu_validation = true;
		config.validation = true;
		config.deterministic = true;
		config.effective_modes.push_back(runtime_mode_name(RuntimeMode::validation));
		config.effective_modes.push_back(runtime_mode_name(RuntimeMode::deterministic));
		{
			AcceleratorDiagnostic diagnostic;
			diagnostic.outcome = AcceleratorOutcome::cpu_fallback;
			diagnostic.status = "cpu_fallback";
			diagnostic.reason = "accelerator_unavailable";
			diagnostic.workload = "runtime.gpu_validation";
			diagnostic.backend = backend;
			diagnostic.state = AcceleratorState::enabled;
			config.diagnostics.push_back(diagnostic);
		}
		break;
	case RuntimeMode::normal:
		break;
	}
	return config;
}

inline bool validate_runtime_mode(const RuntimeModeConfig& config,
                                  bool has_benchmark_report,
                                  std::string& error)
{
	if (config.benchmark && !has_benchmark_report) {
		error = "--mode benchmark requires --benchmark";
		return false;
	}
	return true;
}

inline std::string to_runtime_mode_text(const RuntimeModeConfig& config)
{
	std::ostringstream out;
	out << runtime_mode_name(config.selected) << " backend=" << config.backend << " effective=";
	for (std::size_t i = 0; i < config.effective_modes.size(); ++i) {
		if (i != 0) {
			out << ',';
		}
		out << config.effective_modes[i];
	}
	return out.str();
}

inline std::string to_runtime_mode_report_json(const RuntimeModeConfig& config)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"selected_mode\":\""
	    << accelerator_json_escape(runtime_mode_name(config.selected))
	    << "\",\"effective_modes\":[";
	for (std::size_t i = 0; i < config.effective_modes.size(); ++i) {
		if (i != 0) {
			out << ',';
		}
		out << '"' << accelerator_json_escape(config.effective_modes[i]) << '"';
	}
	out << "],\"build\":{\"type\":\"" << accelerator_json_escape(config.build.type)
	    << "\",\"cuda\":" << (config.build.cuda ? "true" : "false")
	    << ",\"llvm\":" << (config.build.llvm ? "true" : "false")
	    << ",\"vulkan\":" << (config.build.vulkan ? "true" : "false")
	    << "},\"runtime\":{\"backend\":\"" << accelerator_json_escape(config.backend)
	    << "\",\"backend_available\":"
	    << (runtime_backend_available(config.backend) ? "true" : "false")
	    << ",\"debug\":" << (config.debug ? "true" : "false")
	    << ",\"trace\":" << (config.trace ? "true" : "false")
	    << ",\"validation\":" << (config.validation ? "true" : "false")
	    << ",\"deterministic\":" << (config.deterministic ? "true" : "false")
	    << ",\"benchmark\":" << (config.benchmark ? "true" : "false")
	    << ",\"gpu_validation\":" << (config.gpu_validation ? "true" : "false")
	    << "},\"diagnostics\":[";
	for (std::size_t i = 0; i < config.diagnostics.size(); ++i) {
		if (i != 0) {
			out << ',';
		}
		out << to_accelerator_diagnostic_json(config.diagnostics[i]);
	}
	out << "]}";
	return out.str();
}

}
