#pragma once

#include "../../spu/interpreter.h"
#include "../../spu/jit/jit.h"

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace cellforge {

enum class CpuBaselineBackend : std::uint8_t
{
	interpreter,
	jit,
};

struct CpuBaselineWorkload
{
	std::string label;
	spu::u32 load_address = 0x10000;
	std::vector<spu::u32> words;
	spu::u64 max_steps = 64;
};

struct CpuBaselineSample
{
	bool valid = false;
	std::string workload;
	std::string backend;
	spu::u32 load_address = 0;
	spu::u32 program_word_count = 0;
	spu::u64 program_digest = 0;
	spu::u64 max_steps = 0;
	spu::u64 steps = 0;
	bool halted = false;
	bool illegal = false;
	bool memory_fault = false;
	bool step_limit = false;
	bool stop_requested = false;
	spu::u32 signal = 0;
	spu::u32 illegal_pc = 0;
	spu::u32 pc = 0;
	spu::u32 status = 0;
	spu::u32 npc = 0;
	spu::u64 register_digest = 0;
	spu::u64 local_store_digest = 0;
};

struct CpuBaselinePair
{
	bool valid = false;
	bool match = false;
	std::string workload;
	spu::u32 load_address = 0;
	spu::u32 program_word_count = 0;
	spu::u64 program_digest = 0;
	spu::u64 max_steps = 0;
	CpuBaselineSample interpreter;
	CpuBaselineSample jit;
};

inline const char* cpu_baseline_backend_name(CpuBaselineBackend backend)
{
	return backend == CpuBaselineBackend::jit ? "cpu_jit" : "cpu_interpreter";
}

inline std::string cpu_baseline_json_escape(const std::string& value)
{
	static const char hex[] = "0123456789abcdef";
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
				out += "\\u00";
				out += hex[c >> 4];
				out += hex[c & 0xf];
			}
			else
			{
				out += static_cast<char>(c);
			}
		}
	}
	return out;
}

inline spu::u64 cpu_baseline_digest_bytes(const void* data, std::size_t size)
{
	const auto* bytes = static_cast<const unsigned char*>(data);
	spu::u64 hash = 14695981039346656037ull;
	for (std::size_t i = 0; i < size; ++i)
	{
		hash ^= bytes[i];
		hash *= 1099511628211ull;
	}
	return hash;
}

inline spu::u64 cpu_baseline_program_digest(const std::vector<spu::u32>& words)
{
	spu::u64 hash = 14695981039346656037ull;
	for (spu::u32 word : words)
	{
		const unsigned char bytes[4] = {
		    static_cast<unsigned char>(word >> 24),
		    static_cast<unsigned char>(word >> 16),
		    static_cast<unsigned char>(word >> 8),
		    static_cast<unsigned char>(word),
		};
		for (unsigned char byte : bytes)
		{
			hash ^= byte;
			hash *= 1099511628211ull;
		}
	}
	return hash;
}

inline bool cpu_baseline_workload_valid(const CpuBaselineWorkload& workload)
{
	if (workload.label.empty() || workload.words.empty() || workload.max_steps == 0)
	{
		return false;
	}
	if (workload.load_address % 4 != 0 || workload.load_address >= spu::spu_ls_size)
	{
		return false;
	}
	const std::uint64_t end = static_cast<std::uint64_t>(workload.load_address) +
	                          static_cast<std::uint64_t>(workload.words.size()) * 4;
	return end <= static_cast<std::uint64_t>(spu::spu_ls_size);
}

inline CpuBaselineSample run_cpu_baseline(const CpuBaselineWorkload& workload,
                                          CpuBaselineBackend backend)
{
	CpuBaselineSample sample;
	sample.workload = workload.label;
	sample.backend = cpu_baseline_backend_name(backend);
	sample.load_address = workload.load_address;
	sample.program_word_count = static_cast<spu::u32>(workload.words.size());
	sample.max_steps = workload.max_steps;
	if (!cpu_baseline_workload_valid(workload))
	{
		return sample;
	}
	sample.program_digest = cpu_baseline_program_digest(workload.words);

	spu::SpuState state;
	state.clear();
	for (std::size_t i = 0; i < workload.words.size(); ++i)
	{
		state.ls.write_word(workload.load_address + static_cast<spu::u32>(i) * 4,
		                    workload.words[i]);
	}
	state.pc = workload.load_address;

	const spu::SpuRunResult result = backend == CpuBaselineBackend::jit
	    ? spu::spu_run_jit(state, workload.max_steps)
	    : spu::spu_run(state, workload.max_steps);

	sample.valid = true;
	sample.steps = result.steps;
	sample.halted = result.halted;
	sample.illegal = result.illegal;
	sample.memory_fault = result.memory_fault;
	sample.step_limit = result.step_limit;
	sample.stop_requested = result.stop_requested;
	sample.signal = result.signal;
	sample.illegal_pc = result.illegal_pc;
	sample.pc = state.pc;
	sample.status = state.status;
	sample.npc = state.npc;

	spu::u64 register_hash = 14695981039346656037ull;
	for (const auto& reg : state.r)
	{
		for (unsigned i = 0; i < 16; ++i)
		{
			register_hash ^= reg.b[i];
			register_hash *= 1099511628211ull;
		}
	}
	sample.register_digest = register_hash;
	sample.local_store_digest =
	    cpu_baseline_digest_bytes(state.ls.data.data(), state.ls.data.size());
	return sample;
}

inline bool cpu_baseline_samples_equal(const CpuBaselineSample& left,
                                       const CpuBaselineSample& right)
{
	return left.valid == right.valid &&
	       left.workload == right.workload &&
	       left.load_address == right.load_address &&
	       left.program_word_count == right.program_word_count &&
	       left.program_digest == right.program_digest &&
	       left.max_steps == right.max_steps &&
	       left.steps == right.steps &&
	       left.halted == right.halted &&
	       left.illegal == right.illegal &&
	       left.memory_fault == right.memory_fault &&
	       left.step_limit == right.step_limit &&
	       left.stop_requested == right.stop_requested &&
	       left.signal == right.signal &&
	       left.illegal_pc == right.illegal_pc &&
	       left.pc == right.pc &&
	       left.status == right.status &&
	       left.npc == right.npc &&
	       left.register_digest == right.register_digest &&
	       left.local_store_digest == right.local_store_digest;
}

inline CpuBaselinePair run_cpu_baseline_pair(const CpuBaselineWorkload& workload)
{
	CpuBaselinePair pair;
	pair.workload = workload.label;
	pair.load_address = workload.load_address;
	pair.program_word_count = static_cast<spu::u32>(workload.words.size());
	pair.max_steps = workload.max_steps;
	if (!cpu_baseline_workload_valid(workload))
	{
		return pair;
	}
	pair.program_digest = cpu_baseline_program_digest(workload.words);

	pair.interpreter = run_cpu_baseline(workload, CpuBaselineBackend::interpreter);
	pair.jit = run_cpu_baseline(workload, CpuBaselineBackend::jit);
	pair.valid = pair.interpreter.valid && pair.jit.valid;
	pair.match = pair.valid && cpu_baseline_samples_equal(pair.interpreter, pair.jit);
	return pair;
}

inline std::string to_cpu_baseline_sample_json(const CpuBaselineSample& sample)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (sample.valid ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(sample.workload)
	    << "\",\"backend\":\"" << cpu_baseline_json_escape(sample.backend)
	    << "\",\"load_address\":" << sample.load_address
	    << ",\"program_word_count\":" << sample.program_word_count
	    << ",\"program_digest\":" << sample.program_digest
	    << ",\"max_steps\":" << sample.max_steps
	    << ",\"steps\":" << sample.steps
	    << ",\"halted\":" << (sample.halted ? "true" : "false")
	    << ",\"illegal\":" << (sample.illegal ? "true" : "false")
	    << ",\"memory_fault\":" << (sample.memory_fault ? "true" : "false")
	    << ",\"step_limit\":" << (sample.step_limit ? "true" : "false")
	    << ",\"stop_requested\":" << (sample.stop_requested ? "true" : "false")
	    << ",\"signal\":" << sample.signal
	    << ",\"illegal_pc\":" << sample.illegal_pc
	    << ",\"pc\":" << sample.pc
	    << ",\"status\":" << sample.status
	    << ",\"npc\":" << sample.npc
	    << ",\"register_digest\":" << sample.register_digest
	    << ",\"local_store_digest\":" << sample.local_store_digest << '}';
	return out.str();
}

inline std::string to_cpu_baseline_pair_json(const CpuBaselinePair& pair)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (pair.valid ? "true" : "false")
	    << ",\"match\":" << (pair.match ? "true" : "false")
	    << ",\"workload\":\"" << cpu_baseline_json_escape(pair.workload)
	    << "\",\"load_address\":" << pair.load_address
	    << ",\"program_word_count\":" << pair.program_word_count
	    << ",\"program_digest\":" << pair.program_digest
	    << ",\"max_steps\":" << pair.max_steps
	    << ",\"interpreter\":" << to_cpu_baseline_sample_json(pair.interpreter)
	    << ",\"jit\":" << to_cpu_baseline_sample_json(pair.jit) << '}';
	return out.str();
}

}
