#include "vertex_program_decoder.h"

#include <array>
#include <iomanip>
#include <sstream>

namespace cellforge::rsx {
namespace {

constexpr std::array<const char*, 32> kVectorNames{
	"NOP", "MOV", "MUL", "ADD", "MAD", "DP3", "DPH", "DP4",
	"DST", "MIN", "MAX", "SLT", "SGE", "ARL", "FRC", "FLR",
	"SEQ", "SFL", "SGT", "SLE", "SNE", "STR", "SSG", nullptr,
	nullptr, "TXL", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
};

constexpr std::array<const char*, 32> kScalarNames{
	"NOP", "MOV", "RCP", "RCC", "RSQ", "EXP", "LOG", "LIT",
	"BRA", "BRI", "CAL", "CLI", "RET", "LG2", "EX2", "SIN",
	"COS", "BRB", "CLB", "PSH", "POP", nullptr, nullptr, nullptr,
	nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
};

VertexSource decode_source(u32 raw, u32 input_index, u32 constant_index)
{
	VertexSource out;
	out.type = static_cast<VertexRegisterType>(raw & 3u);
	switch (out.type)
	{
	case VertexRegisterType::temporary: out.index = (raw >> 2) & 0x3fu; break;
	case VertexRegisterType::input: out.index = input_index; break;
	case VertexRegisterType::constant: out.index = constant_index; break;
	case VertexRegisterType::invalid: out.index = 0; break;
	}
	out.swizzle = {
		static_cast<u8>((raw >> 14) & 3u),
		static_cast<u8>((raw >> 12) & 3u),
		static_cast<u8>((raw >> 10) & 3u),
		static_cast<u8>((raw >> 8) & 3u),
	};
	out.negate = ((raw >> 16) & 1u) != 0;
	return out;
}

const char* register_type_name(VertexRegisterType type)
{
	switch (type)
	{
	case VertexRegisterType::temporary: return "temporary";
	case VertexRegisterType::input: return "input";
	case VertexRegisterType::constant: return "constant";
	case VertexRegisterType::invalid: return "invalid";
	}
	return "invalid";
}

} // namespace

VertexProgramDecodeResult decode_vertex_program(std::span<const u32> words,
                                                u32 start_instruction)
{
	VertexProgramDecodeResult out;
	if (words.empty() || (words.size() % 4) != 0)
	{
		out.errors.emplace_back("vertex program word count must be a non-zero multiple of four");
		return out;
	}
	const u32 instruction_count = static_cast<u32>(words.size() / 4);
	if (start_instruction >= instruction_count)
	{
		out.errors.emplace_back("transform program start is outside the uploaded instruction range");
		return out;
	}

	out.instructions.reserve(instruction_count - start_instruction);
	for (u32 i = start_instruction; i < instruction_count; ++i)
	{
		const u32 d0 = words[i * 4 + 0];
		const u32 d1 = words[i * 4 + 1];
		const u32 d2 = words[i * 4 + 2];
		const u32 d3 = words[i * 4 + 3];

		VertexInstructionIr inst;
		inst.index = i;
		inst.raw = {d0, d1, d2, d3};
		inst.vector_opcode = (d1 >> 22) & 0x1fu;
		inst.scalar_opcode = (d1 >> 27) & 0x1fu;
		if (kVectorNames[inst.vector_opcode])
		{
			inst.vector_name = kVectorNames[inst.vector_opcode];
			inst.vector_supported = true;
		}
		else
		{
			inst.vector_name = "UNSUPPORTED";
			std::ostringstream error;
			error << "instruction " << i << " has unsupported vector opcode 0x"
			      << std::hex << inst.vector_opcode;
			out.errors.push_back(error.str());
		}
		if (kScalarNames[inst.scalar_opcode])
		{
			inst.scalar_name = kScalarNames[inst.scalar_opcode];
			inst.scalar_supported = true;
		}
		else
		{
			inst.scalar_name = "UNSUPPORTED";
			std::ostringstream error;
			error << "instruction " << i << " has unsupported scalar opcode 0x"
			      << std::hex << inst.scalar_opcode;
			out.errors.push_back(error.str());
		}

		const u32 src0 = ((d1 & 0xffu) << 9) | (d2 >> 23);
		const u32 src1 = (d2 >> 6) & 0x1ffffu;
		const u32 src2 = ((d2 & 0x3fu) << 11) | (d3 >> 21);
		const u32 input_index = (d1 >> 8) & 0xfu;
		const u32 constant_index = (d1 >> 12) & 0x3ffu;
		inst.sources = {
			decode_source(src0, input_index, constant_index),
			decode_source(src1, input_index, constant_index),
			decode_source(src2, input_index, constant_index),
		};
		for (u32 n = 0; n < inst.sources.size(); ++n)
		{
			if (inst.sources[n].type == VertexRegisterType::invalid)
			{
				std::ostringstream error;
				error << "instruction " << i << " source " << n << " uses invalid register type 0";
				out.errors.push_back(error.str());
			}
		}

		inst.vector_result = ((d0 >> 30) & 1u) != 0;
		inst.vector_temporary = (d0 >> 15) & 0x3fu;
		inst.scalar_temporary = (d3 >> 7) & 0x3fu;
		inst.result_register = (d3 >> 2) & 0x1fu;
		inst.vector_writes_result = inst.vector_result && inst.result_register != 0x1fu;
		inst.scalar_writes_result = !inst.vector_result && inst.result_register != 0x1fu;
		inst.vector_write_mask = static_cast<u8>((((d3 >> 16) & 1u) << 0) |
		                                          (((d3 >> 15) & 1u) << 1) |
		                                          (((d3 >> 14) & 1u) << 2) |
		                                          (((d3 >> 13) & 1u) << 3));
		inst.scalar_write_mask = static_cast<u8>((((d3 >> 20) & 1u) << 0) |
		                                          (((d3 >> 19) & 1u) << 1) |
		                                          (((d3 >> 18) & 1u) << 2) |
		                                          (((d3 >> 17) & 1u) << 3));
		inst.condition = static_cast<u8>((d0 >> 10) & 7u);
		inst.condition_test = ((d0 >> 13) & 1u) != 0;
		inst.saturate = ((d0 >> 26) & 1u) != 0;
		inst.indexed_constant = ((d3 >> 1) & 1u) != 0;
		inst.end = (d3 & 1u) != 0;
		out.instructions.push_back(std::move(inst));
	}

	if (!out.instructions.back().end)
	{
		out.errors.emplace_back("uploaded vertex program ends without the RSX END bit");
	}
	out.valid = out.errors.empty();
	return out;
}

std::string vertex_program_ir_json(const VertexProgramDecodeResult& decoded)
{
	std::ostringstream out;
	out << "{\"valid\":" << (decoded.valid ? "true" : "false") << ",\"instructions\":[";
	for (std::size_t i = 0; i < decoded.instructions.size(); ++i)
	{
		if (i) out << ',';
		const auto& inst = decoded.instructions[i];
		out << "{\"index\":" << inst.index << ",\"raw\":[";
		for (u32 n = 0; n < 4; ++n)
		{
			if (n) out << ',';
			out << "\"0x" << std::hex << inst.raw[n] << "\"";
		}
		out << std::dec << "],\"vector\":{\"opcode\":" << inst.vector_opcode
		    << ",\"name\":\"" << inst.vector_name << "\",\"supported\":"
		    << (inst.vector_supported ? "true" : "false") << "}"
		    << ",\"scalar\":{\"opcode\":" << inst.scalar_opcode
		    << ",\"name\":\"" << inst.scalar_name << "\",\"supported\":"
		    << (inst.scalar_supported ? "true" : "false") << "},\"sources\":[";
		for (u32 n = 0; n < inst.sources.size(); ++n)
		{
			if (n) out << ',';
			const auto& src = inst.sources[n];
			out << "{\"type\":\"" << register_type_name(src.type) << "\",\"index\":" << src.index
			    << ",\"swizzle\":[" << u32(src.swizzle[0]) << ',' << u32(src.swizzle[1]) << ','
			    << u32(src.swizzle[2]) << ',' << u32(src.swizzle[3]) << "],\"negate\":"
			    << (src.negate ? "true" : "false") << '}';
		}
		out << "],\"vector_result\":" << (inst.vector_result ? "true" : "false")
		    << ",\"vector_temporary\":" << inst.vector_temporary
		    << ",\"scalar_temporary\":" << inst.scalar_temporary
		    << ",\"result_register\":" << inst.result_register
		    << ",\"vector_writes_result\":" << (inst.vector_writes_result ? "true" : "false")
		    << ",\"scalar_writes_result\":" << (inst.scalar_writes_result ? "true" : "false")
		    << ",\"vector_write_mask\":" << u32(inst.vector_write_mask)
		    << ",\"scalar_write_mask\":" << u32(inst.scalar_write_mask)
		    << ",\"condition\":" << u32(inst.condition)
		    << ",\"condition_test\":" << (inst.condition_test ? "true" : "false")
		    << ",\"saturate\":" << (inst.saturate ? "true" : "false")
		    << ",\"indexed_constant\":" << (inst.indexed_constant ? "true" : "false")
		    << ",\"end\":" << (inst.end ? "true" : "false") << '}';
	}
	out << "],\"errors\":[";
	for (std::size_t i = 0; i < decoded.errors.size(); ++i)
	{
		if (i) out << ',';
		out << '"' << decoded.errors[i] << '"';
	}
	out << "]}";
	return out.str();
}

} // namespace cellforge::rsx
