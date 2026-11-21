#pragma once

#include "../../spu/decoder.h"

#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge {

inline constexpr spu::u32 kSpuIrMaxProgramWords = 64;
inline constexpr spu::u32 kSpuIrLocalStoreSize = 0x40000;
inline constexpr spu::u32 kSpuIrNoBranchTarget = 0xffffffffu;
inline constexpr spu::u64 kSpuIrMaxSteps = 64;

enum class SpuIrOp : std::uint8_t
{
	load_immediate_word,
	add_word,
	subtract_word,
	multiply_add_low,
	add_immediate_word,
	compare_greater_than_immediate,
	branch_if_non_zero,
	branch_if_zero,
	synchronize,
	data_synchronization,
	stop,
};

struct SpuIrInstruction
{
	SpuIrOp op = SpuIrOp::stop;
	spu::u32 source_word = 0;
	spu::u32 source_pc = 0;
	spu::u32 rt = 0;
	spu::u32 ra = 0;
	spu::u32 rb = 0;
	spu::u32 rt4 = 0;
	spu::u32 immediate = 0;
	spu::u32 branch_target_index = kSpuIrNoBranchTarget;
};

struct SpuIrTranslation
{
	bool valid = false;
	std::string reason;
	spu::u32 load_address = 0;
	spu::u32 program_word_count = 0;
	spu::u64 program_digest = 0;
	spu::u32 branch_count = 0;
	spu::u32 sync_count = 0;
	bool has_stop = false;
	spu::u32 stop_signal = 0;
	spu::u64 max_steps = 0;
	std::vector<SpuIrInstruction> instructions;
};

inline bool operator==(const SpuIrInstruction& lhs, const SpuIrInstruction& rhs)
{
	return lhs.op == rhs.op && lhs.source_word == rhs.source_word && lhs.source_pc == rhs.source_pc &&
	       lhs.rt == rhs.rt && lhs.ra == rhs.ra && lhs.rb == rhs.rb && lhs.rt4 == rhs.rt4 &&
	       lhs.immediate == rhs.immediate && lhs.branch_target_index == rhs.branch_target_index;
}

inline bool operator==(const SpuIrTranslation& lhs, const SpuIrTranslation& rhs)
{
	return lhs.valid == rhs.valid && lhs.reason == rhs.reason && lhs.load_address == rhs.load_address &&
	       lhs.program_word_count == rhs.program_word_count &&
	       lhs.program_digest == rhs.program_digest && lhs.branch_count == rhs.branch_count &&
	       lhs.sync_count == rhs.sync_count && lhs.has_stop == rhs.has_stop &&
	       lhs.stop_signal == rhs.stop_signal && lhs.max_steps == rhs.max_steps &&
	       lhs.instructions == rhs.instructions;
}

inline spu::u64 spu_ir_program_digest(const std::vector<spu::u32>& words)
{
	spu::u64 digest = 1469598103934665603ull;
	for (const spu::u32 word : words)
	{
		for (unsigned shift = 0; shift < 32; shift += 8)
		{
			digest ^= static_cast<spu::u64>((word >> shift) & 0xffu);
			digest *= 1099511628211ull;
		}
	}
	return digest;
}

inline std::string_view spu_ir_op_name(SpuIrOp op)
{
	switch (op)
	{
	case SpuIrOp::load_immediate_word:
		return "load_immediate_word";
	case SpuIrOp::add_word:
		return "add_word";
	case SpuIrOp::subtract_word:
		return "subtract_word";
	case SpuIrOp::multiply_add_low:
		return "multiply_add_low";
	case SpuIrOp::add_immediate_word:
		return "add_immediate_word";
	case SpuIrOp::compare_greater_than_immediate:
		return "compare_greater_than_immediate";
	case SpuIrOp::branch_if_non_zero:
		return "branch_if_non_zero";
	case SpuIrOp::branch_if_zero:
		return "branch_if_zero";
	case SpuIrOp::synchronize:
		return "synchronize";
	case SpuIrOp::data_synchronization:
		return "data_synchronization";
	case SpuIrOp::stop:
		return "stop";
	}
	return "unknown";
}

inline bool spu_ir_is_safe_subset(const SpuIrTranslation& translation)
{
	return translation.valid && translation.has_stop && translation.max_steps != 0 &&
	       translation.instructions.size() == translation.program_word_count;
}

inline std::string spu_ir_json_escape(std::string_view value)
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

inline std::string to_spu_ir_translation_json(const SpuIrTranslation& translation)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (translation.valid ? "true" : "false")
	    << ",\"reason\":\"" << spu_ir_json_escape(translation.reason) << "\",\"load_address\":"
	    << translation.load_address << ",\"program_word_count\":" << translation.program_word_count
	    << ",\"program_digest\":" << translation.program_digest
	    << ",\"branch_count\":" << translation.branch_count
	    << ",\"sync_count\":" << translation.sync_count
	    << ",\"has_stop\":" << (translation.has_stop ? "true" : "false")
	    << ",\"stop_signal\":" << translation.stop_signal
	    << ",\"max_steps\":" << translation.max_steps << ",\"instructions\":[";
	for (std::size_t i = 0; i < translation.instructions.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const SpuIrInstruction& instruction = translation.instructions[i];
		out << "{\"op\":\"" << spu_ir_op_name(instruction.op) << "\",\"source_word\":"
		    << instruction.source_word << ",\"source_pc\":" << instruction.source_pc
		    << ",\"rt\":" << instruction.rt << ",\"ra\":" << instruction.ra
		    << ",\"rb\":" << instruction.rb << ",\"rt4\":" << instruction.rt4
		    << ",\"immediate\":" << instruction.immediate
		    << ",\"branch_target_index\":" << instruction.branch_target_index << '}';
	}
	out << "]}";
	return out.str();
}

inline SpuIrTranslation translate_spu_ir(const std::vector<spu::u32>& words,
                                         spu::u32 load_address = 0x10000)
{
	SpuIrTranslation result;
	result.load_address = load_address;
	result.program_word_count = static_cast<spu::u32>(words.size());
	result.program_digest = spu_ir_program_digest(words);

	const auto reject = [&result, &words, load_address](const char* reason) {
		result = SpuIrTranslation{};
		result.load_address = load_address;
		result.program_word_count = static_cast<spu::u32>(words.size());
		result.program_digest = spu_ir_program_digest(words);
		result.reason = reason;
		return result;
	};

	if (words.empty())
	{
		return reject("empty_program");
	}
	if (words.size() > kSpuIrMaxProgramWords)
	{
		return reject("program_too_large");
	}
	if ((load_address & 3u) != 0)
	{
		return reject("misaligned_load_address");
	}

	const spu::u64 program_bytes = static_cast<spu::u64>(words.size()) * 4u;
	if (load_address >= kSpuIrLocalStoreSize ||
	    program_bytes > static_cast<spu::u64>(kSpuIrLocalStoreSize - load_address))
	{
		return reject("program_outside_local_store");
	}

	for (std::size_t i = 0; i < words.size(); ++i)
	{
		const spu::SpuInstruction decoded = spu::spu_decode(words[i]);
		SpuIrInstruction instruction;
		instruction.source_word = words[i];
		instruction.source_pc = load_address + static_cast<spu::u32>(i) * 4u;
		instruction.rt = decoded.rt;
		instruction.ra = decoded.ra;
		instruction.rb = decoded.rb;
		instruction.rt4 = decoded.rt4;

		switch (decoded.op)
		{
		case spu::SpuOpcode::IL:
		case spu::SpuOpcode::ILHU:
		case spu::SpuOpcode::ILH:
			instruction.op = SpuIrOp::load_immediate_word;
			instruction.immediate = decoded.i16u;
			break;
		case spu::SpuOpcode::A:
			instruction.op = SpuIrOp::add_word;
			break;
		case spu::SpuOpcode::SF:
			instruction.op = SpuIrOp::subtract_word;
			break;
		case spu::SpuOpcode::MPYA:
			instruction.op = SpuIrOp::multiply_add_low;
			break;
		case spu::SpuOpcode::AI:
			instruction.op = SpuIrOp::add_immediate_word;
			instruction.immediate = decoded.i10u;
			break;
		case spu::SpuOpcode::CGTI:
			instruction.op = SpuIrOp::compare_greater_than_immediate;
			instruction.immediate = decoded.i10u;
			break;
		case spu::SpuOpcode::BRNZ:
		case spu::SpuOpcode::BRZ:
		{
			instruction.op = decoded.op == spu::SpuOpcode::BRZ ? SpuIrOp::branch_if_zero
			                                                  : SpuIrOp::branch_if_non_zero;
			instruction.immediate = decoded.i16u;
			const spu::u32 target_pc = spu::spu_branch_target(instruction.source_pc, decoded.i16u);
			const spu::u32 program_end = load_address + static_cast<spu::u32>(program_bytes);
			if (target_pc < load_address || target_pc >= program_end ||
			    ((target_pc - load_address) & 3u) != 0)
			{
				return reject("branch_outside_program");
			}
			instruction.branch_target_index = (target_pc - load_address) / 4u;
			++result.branch_count;
			break;
		}
		case spu::SpuOpcode::SYNC:
			instruction.op = SpuIrOp::synchronize;
			++result.sync_count;
			break;
		case spu::SpuOpcode::DSYNC:
			instruction.op = SpuIrOp::data_synchronization;
			++result.sync_count;
			break;
		case spu::SpuOpcode::STOP:
			if (i + 1u != words.size())
			{
				return reject("stop_not_terminal");
			}
			instruction.op = SpuIrOp::stop;
			result.has_stop = true;
			result.stop_signal = words[i] & 0x3fffu;
			break;
		default:
			return reject("unsupported_opcode");
		}

		result.instructions.push_back(instruction);
	}

	if (!result.has_stop)
	{
		return reject("missing_stop");
	}

	result.max_steps = kSpuIrMaxSteps;
	result.valid = true;
	return result;
}

}
