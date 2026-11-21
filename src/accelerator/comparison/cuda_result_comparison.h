#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge {

inline constexpr std::size_t kCudaStateDomainCount = 6;
inline constexpr std::size_t kCudaComparisonBackendCount = 4;
inline constexpr std::uint32_t kCudaMaxStateWords = 65536;

enum class CudaComparisonBackend : std::uint8_t
{
	interpreter,
	cpu_jit,
	single_cuda,
	batched_cuda,
};

enum class CudaStateDomain : std::uint8_t
{
	registers,
	local_store,
	memory,
	dma,
	channels,
	status,
};

inline constexpr std::array<CudaComparisonBackend, kCudaComparisonBackendCount>
    kCudaComparisonBackends = {
	    CudaComparisonBackend::interpreter,
	    CudaComparisonBackend::cpu_jit,
	    CudaComparisonBackend::single_cuda,
	    CudaComparisonBackend::batched_cuda,
    };

inline constexpr std::array<CudaStateDomain, kCudaStateDomainCount> kCudaStateDomains = {
	CudaStateDomain::registers,
	CudaStateDomain::local_store,
	CudaStateDomain::memory,
	CudaStateDomain::dma,
	CudaStateDomain::channels,
	CudaStateDomain::status,
};

struct CudaStateDigest
{
	CudaStateDomain domain = CudaStateDomain::registers;
	std::uint64_t digest = 0;
	std::uint32_t word_count = 0;
};

struct CudaBackendResult
{
	bool valid = false;
	CudaComparisonBackend backend = CudaComparisonBackend::interpreter;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t steps = 0;
	std::uint32_t signal = 0;
	std::array<CudaStateDigest, kCudaStateDomainCount> states{};
};

struct CudaResultComparison
{
	bool valid = false;
	bool match = false;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t steps = 0;
	std::uint32_t signal = 0;
	std::vector<CudaStateDomain> mismatches;
};

inline bool operator==(const CudaStateDigest& lhs, const CudaStateDigest& rhs)
{
	return lhs.domain == rhs.domain && lhs.digest == rhs.digest && lhs.word_count == rhs.word_count;
}

inline bool operator==(const CudaBackendResult& lhs, const CudaBackendResult& rhs)
{
	return lhs.valid == rhs.valid && lhs.backend == rhs.backend && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest && lhs.steps == rhs.steps &&
	       lhs.signal == rhs.signal && lhs.states == rhs.states;
}

inline bool operator==(const CudaResultComparison& lhs, const CudaResultComparison& rhs)
{
	return lhs.valid == rhs.valid && lhs.match == rhs.match && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest && lhs.steps == rhs.steps &&
	       lhs.signal == rhs.signal && lhs.mismatches == rhs.mismatches;
}

inline bool cuda_comparison_backend_valid(CudaComparisonBackend backend)
{
	for (const CudaComparisonBackend candidate : kCudaComparisonBackends)
	{
		if (candidate == backend)
		{
			return true;
		}
	}
	return false;
}

inline bool cuda_state_domain_valid(CudaStateDomain domain)
{
	for (const CudaStateDomain candidate : kCudaStateDomains)
	{
		if (candidate == domain)
		{
			return true;
		}
	}
	return false;
}

inline std::string_view cuda_comparison_backend_name(CudaComparisonBackend backend)
{
	switch (backend)
	{
	case CudaComparisonBackend::interpreter:
		return "interpreter";
	case CudaComparisonBackend::cpu_jit:
		return "cpu_jit";
	case CudaComparisonBackend::single_cuda:
		return "single_cuda";
	case CudaComparisonBackend::batched_cuda:
		return "batched_cuda";
	}
	return "unknown";
}

inline std::string_view cuda_state_domain_name(CudaStateDomain domain)
{
	switch (domain)
	{
	case CudaStateDomain::registers:
		return "registers";
	case CudaStateDomain::local_store:
		return "local_store";
	case CudaStateDomain::memory:
		return "memory";
	case CudaStateDomain::dma:
		return "dma";
	case CudaStateDomain::channels:
		return "channels";
	case CudaStateDomain::status:
		return "status";
	}
	return "unknown";
}

inline CudaBackendResult make_cuda_backend_result(
    CudaComparisonBackend backend, const std::string& workload, std::uint64_t program_digest,
    std::uint64_t steps, std::uint32_t signal,
    const std::array<std::uint64_t, kCudaStateDomainCount>& digests,
    const std::array<std::uint32_t, kCudaStateDomainCount>& word_counts)
{
	CudaBackendResult result;
	result.valid = true;
	result.backend = backend;
	result.workload = workload;
	result.program_digest = program_digest;
	result.steps = steps;
	result.signal = signal;
	for (std::size_t i = 0; i < kCudaStateDomainCount; ++i)
	{
		result.states[i] = {kCudaStateDomains[i], digests[i], word_counts[i]};
	}
	return result;
}

inline bool cuda_backend_result_valid(const CudaBackendResult& result)
{
	if (!result.valid || !cuda_comparison_backend_valid(result.backend) || result.workload.empty() ||
	    result.program_digest == 0 || result.steps == 0 || result.signal > 0x3fffu)
	{
		return false;
	}
	for (std::size_t i = 0; i < kCudaStateDomainCount; ++i)
	{
		if (result.states[i].domain != kCudaStateDomains[i] ||
		    result.states[i].word_count > kCudaMaxStateWords)
		{
			return false;
		}
	}
	return true;
}

inline bool cuda_backend_results_equal(const CudaBackendResult& lhs, const CudaBackendResult& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest && lhs.steps == rhs.steps &&
	       lhs.signal == rhs.signal && lhs.states == rhs.states;
}

inline CudaResultComparison compare_cuda_results(
    const std::array<CudaBackendResult, kCudaComparisonBackendCount>& results)
{
	CudaResultComparison comparison;
	for (std::size_t i = 0; i < kCudaComparisonBackendCount; ++i)
	{
		if (!cuda_backend_result_valid(results[i]) ||
		    results[i].backend != kCudaComparisonBackends[i])
		{
			return comparison;
		}
	}

	const CudaBackendResult& reference = results[0];
	for (std::size_t i = 1; i < kCudaComparisonBackendCount; ++i)
	{
		if (results[i].workload != reference.workload ||
		    results[i].program_digest != reference.program_digest ||
		    results[i].steps != reference.steps || results[i].signal != reference.signal)
		{
			return comparison;
		}
	}

	comparison.workload = reference.workload;
	comparison.program_digest = reference.program_digest;
	comparison.steps = reference.steps;
	comparison.signal = reference.signal;
	for (const CudaStateDomain domain : kCudaStateDomains)
	{
		const std::size_t index = static_cast<std::size_t>(domain);
		bool matches = true;
		for (std::size_t i = 1; i < kCudaComparisonBackendCount; ++i)
		{
			if (!(results[i].states[index] == reference.states[index]))
			{
				matches = false;
				break;
			}
		}
		if (!matches)
		{
			comparison.mismatches.push_back(domain);
		}
	}
	comparison.valid = true;
	comparison.match = comparison.mismatches.empty();
	return comparison;
}

inline std::string cuda_result_json_escape(std::string_view value)
{
	std::string escaped;
	escaped.reserve(value.size());
	for (const char ch : value)
	{
		if (ch == '"' || ch == '\\')
		{
			escaped.push_back('\\');
		}
		escaped.push_back(ch);
	}
	return escaped;
}

inline std::string to_cuda_result_comparison_json(const CudaResultComparison& comparison)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (comparison.valid ? "true" : "false")
	    << ",\"match\":" << (comparison.match ? "true" : "false")
	    << ",\"workload\":\"" << cuda_result_json_escape(comparison.workload)
	    << "\",\"program_digest\":" << comparison.program_digest
	    << ",\"steps\":" << comparison.steps << ",\"signal\":" << comparison.signal
	    << ",\"backends\":[";
	for (std::size_t i = 0; i < kCudaComparisonBackendCount; ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << cuda_comparison_backend_name(kCudaComparisonBackends[i]) << '"';
	}
	out << "],\"domains\":[";
	for (std::size_t i = 0; i < kCudaStateDomainCount; ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << cuda_state_domain_name(kCudaStateDomains[i]) << '"';
	}
	out << "],\"mismatches\":[";
	for (std::size_t i = 0; i < comparison.mismatches.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << cuda_state_domain_name(comparison.mismatches[i]) << '"';
	}
	out << "]}";
	return out.str();
}

}
