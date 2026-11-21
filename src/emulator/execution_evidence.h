#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "../debug/replay.h"
#include "accelerator_fallback.h"

namespace cellforge {

enum class ExecutionEvidenceDomain : std::uint8_t
{
	ppu,
	spu,
	dma,
	memory,
	kernel,
	rsx,
};

struct ExecutionEvidenceRecord
{
	ExecutionEvidenceDomain domain = ExecutionEvidenceDomain::ppu;
	std::string witness;
	std::string fixture;
	std::string observation;
	bool observed = false;
	bool deterministic = false;
	std::uint64_t digest = 0;
	std::string gaps;
};

inline constexpr std::size_t execution_evidence_domain_count = 6;

inline constexpr std::array<ExecutionEvidenceDomain, execution_evidence_domain_count>
    execution_evidence_domains{
        ExecutionEvidenceDomain::ppu,
        ExecutionEvidenceDomain::spu,
        ExecutionEvidenceDomain::dma,
        ExecutionEvidenceDomain::memory,
        ExecutionEvidenceDomain::kernel,
        ExecutionEvidenceDomain::rsx,
    };

inline const char* execution_evidence_domain_name(ExecutionEvidenceDomain domain)
{
	switch (domain)
	{
	case ExecutionEvidenceDomain::ppu: return "ppu";
	case ExecutionEvidenceDomain::spu: return "spu";
	case ExecutionEvidenceDomain::dma: return "dma";
	case ExecutionEvidenceDomain::memory: return "memory";
	case ExecutionEvidenceDomain::kernel: return "kernel";
	case ExecutionEvidenceDomain::rsx: return "rsx";
	}
	return "unknown";
}

inline std::uint64_t execution_evidence_digest(const ExecutionEvidenceRecord& record)
{
	std::ostringstream out;
	out << execution_evidence_domain_name(record.domain) << '|' << record.witness << '|'
	    << record.fixture << '|' << record.observation << '|' << (record.observed ? "1" : "0") << '|'
	    << (record.deterministic ? "1" : "0") << '|' << record.gaps;
	return debug::replay_hash(out.str());
}

inline ExecutionEvidenceRecord make_execution_evidence_record(
    ExecutionEvidenceDomain domain, std::string witness, std::string fixture,
    std::string observation, bool observed = true, bool deterministic = true,
    std::string gaps = {})
{
	ExecutionEvidenceRecord record;
	record.domain = domain;
	record.witness = std::move(witness);
	record.fixture = std::move(fixture);
	record.observation = std::move(observation);
	record.observed = observed;
	record.deterministic = deterministic;
	record.gaps = std::move(gaps);
	record.digest = execution_evidence_digest(record);
	return record;
}

inline const ExecutionEvidenceRecord* execution_evidence_find(
    std::span<const ExecutionEvidenceRecord> records, ExecutionEvidenceDomain domain)
{
	for (const ExecutionEvidenceRecord& record : records)
	{
		if (record.domain == domain)
		{
			return &record;
		}
	}
	return nullptr;
}

inline bool execution_evidence_complete(std::span<const ExecutionEvidenceRecord> records)
{
	std::array<bool, execution_evidence_domain_count> seen{};
	for (const ExecutionEvidenceRecord& record : records)
	{
		const std::size_t index = static_cast<std::size_t>(record.domain);
		if (index >= execution_evidence_domain_count || seen[index])
		{
			return false;
		}
		seen[index] = true;
		if (!record.observed || !record.deterministic || !record.gaps.empty() ||
		    record.digest != execution_evidence_digest(record))
		{
			return false;
		}
	}
	for (bool present : seen)
	{
		if (!present)
		{
			return false;
		}
	}
	return true;
}

inline std::string to_execution_evidence_json(std::span<const ExecutionEvidenceRecord> records)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"complete\":"
	    << (execution_evidence_complete(records) ? "true" : "false") << ",\"records\":[";
	for (std::size_t i = 0; i < execution_evidence_domains.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const ExecutionEvidenceDomain domain = execution_evidence_domains[i];
		const ExecutionEvidenceRecord* record = execution_evidence_find(records, domain);
		out << "{\"domain\":\"" << execution_evidence_domain_name(domain) << "\",\"witness\":\""
		    << accelerator_json_escape(record != nullptr ? record->witness : std::string{})
		    << "\",\"fixture\":\""
		    << accelerator_json_escape(record != nullptr ? record->fixture : std::string{})
		    << "\",\"observation\":\""
		    << accelerator_json_escape(record != nullptr ? record->observation : std::string{})
		    << "\",\"observed\":" << (record != nullptr && record->observed ? "true" : "false")
		    << ",\"deterministic\":"
		    << (record != nullptr && record->deterministic ? "true" : "false")
		    << ",\"digest\":" << (record != nullptr ? record->digest : 0) << ",\"gaps\":\""
		    << accelerator_json_escape(record != nullptr ? record->gaps : std::string{}) << "\"}";
	}
	out << "]}";
	return out.str();
}

}
