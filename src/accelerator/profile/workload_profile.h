#pragma once

#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

#include "../ir/spu_ir_translation.h"

namespace cellforge {

inline constexpr std::uint64_t kWorkloadProfileMaxInstructions = 65536;
inline constexpr std::uint64_t kWorkloadProfileMaxBytes = 1073741824ull;
inline constexpr std::uint64_t kWorkloadProfileMaxTasks = 65536;

struct WorkloadProfile
{
	bool valid = false;
	std::string workload;
	std::uint64_t program_digest = 0;
	std::uint64_t instruction_count = 0;
	std::uint64_t scalar_instruction_count = 0;
	std::uint64_t vector_instruction_count = 0;
	std::uint64_t branch_instruction_count = 0;
	std::uint64_t memory_instruction_count = 0;
	std::uint64_t dma_instruction_count = 0;
	std::uint64_t synchronization_instruction_count = 0;
	std::uint64_t other_instruction_count = 0;
	std::uint64_t program_bytes = 0;
	std::uint64_t input_bytes = 0;
	std::uint64_t output_bytes = 0;
	std::uint64_t local_store_bytes = 0;
	std::uint64_t total_bytes = 0;
	std::uint64_t independent_task_count = 0;
};

struct WorkloadProfileIrCounts
{
	std::uint64_t scalar_instruction_count = 0;
	std::uint64_t branch_instruction_count = 0;
	std::uint64_t synchronization_instruction_count = 0;
	std::uint64_t other_instruction_count = 0;
};

inline bool operator==(const WorkloadProfile& lhs, const WorkloadProfile& rhs)
{
	return lhs.valid == rhs.valid && lhs.workload == rhs.workload &&
	       lhs.program_digest == rhs.program_digest &&
	       lhs.instruction_count == rhs.instruction_count &&
	       lhs.scalar_instruction_count == rhs.scalar_instruction_count &&
	       lhs.vector_instruction_count == rhs.vector_instruction_count &&
	       lhs.branch_instruction_count == rhs.branch_instruction_count &&
	       lhs.memory_instruction_count == rhs.memory_instruction_count &&
	       lhs.dma_instruction_count == rhs.dma_instruction_count &&
	       lhs.synchronization_instruction_count == rhs.synchronization_instruction_count &&
	       lhs.other_instruction_count == rhs.other_instruction_count &&
	       lhs.program_bytes == rhs.program_bytes && lhs.input_bytes == rhs.input_bytes &&
	       lhs.output_bytes == rhs.output_bytes &&
	       lhs.local_store_bytes == rhs.local_store_bytes &&
	       lhs.total_bytes == rhs.total_bytes &&
	       lhs.independent_task_count == rhs.independent_task_count;
}

inline bool workload_profile_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& out)
{
	if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs)
	{
		return false;
	}
	out = lhs + rhs;
	return true;
}

inline bool workload_profile_mix_count(const WorkloadProfile& profile, std::uint64_t& count)
{
	std::uint64_t total = 0;
	if (!workload_profile_add(total, profile.scalar_instruction_count, total) ||
	    !workload_profile_add(total, profile.vector_instruction_count, total) ||
	    !workload_profile_add(total, profile.branch_instruction_count, total) ||
	    !workload_profile_add(total, profile.memory_instruction_count, total) ||
	    !workload_profile_add(total, profile.dma_instruction_count, total) ||
	    !workload_profile_add(total, profile.synchronization_instruction_count, total) ||
	    !workload_profile_add(total, profile.other_instruction_count, total))
	{
		return false;
	}
	count = total;
	return true;
}

inline bool workload_profile_total_bytes(const WorkloadProfile& profile, std::uint64_t& bytes)
{
	std::uint64_t total = 0;
	if (!workload_profile_add(total, profile.program_bytes, total) ||
	    !workload_profile_add(total, profile.input_bytes, total) ||
	    !workload_profile_add(total, profile.output_bytes, total) ||
	    !workload_profile_add(total, profile.local_store_bytes, total))
	{
		return false;
	}
	bytes = total;
	return true;
}

inline WorkloadProfile make_workload_profile(
    const std::string& workload, std::uint64_t program_digest, std::uint64_t instruction_count,
    std::uint64_t scalar_instruction_count, std::uint64_t vector_instruction_count,
    std::uint64_t branch_instruction_count, std::uint64_t memory_instruction_count,
    std::uint64_t dma_instruction_count, std::uint64_t synchronization_instruction_count,
    std::uint64_t other_instruction_count, std::uint64_t program_bytes, std::uint64_t input_bytes,
    std::uint64_t output_bytes, std::uint64_t local_store_bytes,
    std::uint64_t independent_task_count)
{
	WorkloadProfile profile;
	profile.valid = true;
	profile.workload = workload;
	profile.program_digest = program_digest;
	profile.instruction_count = instruction_count;
	profile.scalar_instruction_count = scalar_instruction_count;
	profile.vector_instruction_count = vector_instruction_count;
	profile.branch_instruction_count = branch_instruction_count;
	profile.memory_instruction_count = memory_instruction_count;
	profile.dma_instruction_count = dma_instruction_count;
	profile.synchronization_instruction_count = synchronization_instruction_count;
	profile.other_instruction_count = other_instruction_count;
	profile.program_bytes = program_bytes;
	profile.input_bytes = input_bytes;
	profile.output_bytes = output_bytes;
	profile.local_store_bytes = local_store_bytes;
	profile.independent_task_count = independent_task_count;
	if (!workload_profile_total_bytes(profile, profile.total_bytes))
	{
		return WorkloadProfile{};
	}
	return profile;
}

inline bool workload_profile_valid(const WorkloadProfile& profile)
{
	if (!profile.valid || profile.workload.empty() || profile.program_digest == 0 ||
	    profile.instruction_count == 0 || profile.instruction_count > kWorkloadProfileMaxInstructions ||
	    profile.independent_task_count == 0 ||
	    profile.independent_task_count > kWorkloadProfileMaxTasks || profile.program_bytes == 0)
	{
		return false;
	}
	if (profile.program_bytes > kWorkloadProfileMaxBytes ||
	    profile.input_bytes > kWorkloadProfileMaxBytes ||
	    profile.output_bytes > kWorkloadProfileMaxBytes ||
	    profile.local_store_bytes > kWorkloadProfileMaxBytes ||
	    profile.total_bytes > kWorkloadProfileMaxBytes)
	{
		return false;
	}
	std::uint64_t mix_count = 0;
	std::uint64_t total_bytes = 0;
	if (!workload_profile_mix_count(profile, mix_count) ||
	    mix_count != profile.instruction_count ||
	    !workload_profile_total_bytes(profile, total_bytes) ||
	    total_bytes != profile.total_bytes)
	{
		return false;
	}
	return true;
}

inline WorkloadProfileIrCounts workload_profile_count_ir(const SpuIrTranslation& translation)
{
	WorkloadProfileIrCounts counts;
	for (const SpuIrInstruction& instruction : translation.instructions)
	{
		switch (instruction.op)
		{
		case SpuIrOp::load_immediate_word:
		case SpuIrOp::add_word:
		case SpuIrOp::subtract_word:
		case SpuIrOp::multiply_add_low:
		case SpuIrOp::add_immediate_word:
		case SpuIrOp::compare_greater_than_immediate:
			++counts.scalar_instruction_count;
			break;
		case SpuIrOp::branch_if_non_zero:
		case SpuIrOp::branch_if_zero:
			++counts.branch_instruction_count;
			break;
		case SpuIrOp::synchronize:
		case SpuIrOp::data_synchronization:
			++counts.synchronization_instruction_count;
			break;
		case SpuIrOp::stop:
			++counts.other_instruction_count;
			break;
		}
	}
	return counts;
}

inline WorkloadProfile make_workload_profile_from_spu_ir(
    const std::string& workload, const SpuIrTranslation& translation,
    std::uint64_t vector_instruction_count, std::uint64_t memory_instruction_count,
    std::uint64_t dma_instruction_count, std::uint64_t input_bytes, std::uint64_t output_bytes,
    std::uint64_t local_store_bytes, std::uint64_t independent_task_count)
{
	if (!spu_ir_is_safe_subset(translation) ||
	    translation.program_word_count > kWorkloadProfileMaxInstructions ||
	    translation.program_word_count > std::numeric_limits<std::uint64_t>::max() / 4u)
	{
		return WorkloadProfile{};
	}

	const WorkloadProfileIrCounts counts = workload_profile_count_ir(translation);
	if (counts.branch_instruction_count != translation.branch_count ||
	    counts.synchronization_instruction_count != translation.sync_count)
	{
		return WorkloadProfile{};
	}

	std::uint64_t known_instructions = 0;
	if (!workload_profile_add(known_instructions, counts.scalar_instruction_count,
	                          known_instructions) ||
	    !workload_profile_add(known_instructions, vector_instruction_count, known_instructions) ||
	    !workload_profile_add(known_instructions, counts.branch_instruction_count,
	                          known_instructions) ||
	    !workload_profile_add(known_instructions, memory_instruction_count, known_instructions) ||
	    !workload_profile_add(known_instructions, dma_instruction_count, known_instructions) ||
	    !workload_profile_add(known_instructions, counts.synchronization_instruction_count,
	                          known_instructions) ||
	    known_instructions > translation.program_word_count)
	{
		return WorkloadProfile{};
	}

	return make_workload_profile(
	    workload, translation.program_digest, translation.program_word_count,
	    counts.scalar_instruction_count, vector_instruction_count, counts.branch_instruction_count,
	    memory_instruction_count, dma_instruction_count, counts.synchronization_instruction_count,
	    translation.program_word_count - known_instructions,
	    static_cast<std::uint64_t>(translation.program_word_count) * 4u, input_bytes, output_bytes,
	    local_store_bytes, independent_task_count);
}

inline std::string workload_profile_json_escape(std::string_view value)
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

inline std::string to_workload_profile_json(const WorkloadProfile& profile)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"valid\":" << (profile.valid ? "true" : "false")
	    << ",\"workload\":\"" << workload_profile_json_escape(profile.workload)
	    << "\",\"program_digest\":" << profile.program_digest
	    << ",\"instruction_mix\":{\"total\":" << profile.instruction_count
	    << ",\"scalar\":" << profile.scalar_instruction_count
	    << ",\"vector\":" << profile.vector_instruction_count
	    << ",\"branch\":" << profile.branch_instruction_count
	    << ",\"memory\":" << profile.memory_instruction_count
	    << ",\"dma\":" << profile.dma_instruction_count
	    << ",\"synchronization\":" << profile.synchronization_instruction_count
	    << ",\"other\":" << profile.other_instruction_count
	    << "},\"size\":{\"program\":" << profile.program_bytes
	    << ",\"input\":" << profile.input_bytes << ",\"output\":" << profile.output_bytes
	    << ",\"local_store\":" << profile.local_store_bytes
	    << ",\"total\":" << profile.total_bytes
	    << "},\"independent_tasks\":" << profile.independent_task_count << '}';
	return out.str();
}

}
