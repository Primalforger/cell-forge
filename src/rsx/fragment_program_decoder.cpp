#include "fragment_program_decoder.h"

#include <array>
#include <iomanip>
#include <sstream>
#include <utility>

namespace cellforge::rsx {
namespace {

constexpr std::array<const char*, 72> kOpcodeNames{
	"NOP", "MOV", "MUL", "ADD", "MAD", "DP3", "DP4", "DST",
	"MIN", "MAX", "SLT", "SGE", "SLE", "SGT", "SNE", "SEQ",
	"FRC", "FLR", "KIL", "PK4", "UP4", "DDX", "DDY", "TEX",
	"TXP", "TXD", "RCP", "RSQ", "EX2", "LG2", "LIT", "LRP",
	"STR", "SFL", "COS", "SIN", "PK2", "UP2", "POW", "PKB",
	"UPB", "PK16", "UP16", "BEM", "PKG", "UPG", "DP2A", "TXL",
	"UNK_30", "TXB", "UNK_32", "TEXBEM", "TXPBEM", "BEMLUM", "REFL", "TIMESWTEX",
	"DP2", "NRM", "DIV", "DIVSQ", "LIF", "FENCT", "FENCB", "UNK_3F",
	"BRK", "CAL", "IFE", "LOOP", "REP", "RET", "OR16_LO", "OR16_HI",
};

u32 read_le_word(const u8* p)
{
	return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24);
}

u32 decode_instruction_word(u32 word)
{
	// RPCS3 FPToCFG::decode_instruction swaps bytes within each 16-bit
	// half-word for every word in a fragment instruction.
	return ((word & 0x00ff00ffu) << 8) | ((word & 0xff00ff00u) >> 8);
}

bool has_constant_source(const u8* instruction)
{
	// Port of fragment_program_utils::is_any_src_constant. v128 is loaded
	// directly from guest memory on RPCS3's x64 host.
	const u32 src0 = read_le_word(instruction + 4);
	const u32 src1 = read_le_word(instruction + 8);
	const u32 src2 = read_le_word(instruction + 12);
	const u64 masked = (static_cast<u64>(src1) | (static_cast<u64>(src2) << 32)) & 0x30000000300ull;
	return (src0 & 0x300u) == 0x200u || static_cast<u32>(masked) == 0x200u ||
	       static_cast<u32>(masked >> 32) == 0x200u;
}

const char* register_type_name(FragmentRegisterType type)
{
	switch (type)
	{
	case FragmentRegisterType::temporary: return "temporary";
	case FragmentRegisterType::input: return "input";
	case FragmentRegisterType::constant: return "constant";
	case FragmentRegisterType::invalid: return "invalid";
	}
	return "invalid";
}

const char* input_name(u32 index)
{
	static constexpr const char* names[] = {
		"WPOS", "COL0", "COL1", "FOGC", "TEX0", "TEX1", "TEX2", "TEX3",
		"TEX4", "TEX5", "TEX6", "TEX7", "TEX8", "TEX9", "SSA",
	};
	return index < std::size(names) ? names[index] : "UNKNOWN";
}

FragmentSource decode_source(u32 raw, u32 attribute, u32 source_index)
{
	FragmentSource out;
	out.type = static_cast<FragmentRegisterType>(raw & 3u);
	if (out.type == FragmentRegisterType::input)
	{
		out.index = attribute;
		out.index_valid = true;
	}
	else if (out.type == FragmentRegisterType::temporary)
	{
		out.index = (raw >> 2) & 0x3fu;
		out.index_valid = true;
	}
	out.fp16 = ((raw >> 8) & 1u) != 0;
	out.swizzle = {
		static_cast<u8>((raw >> 9) & 3u),
		static_cast<u8>((raw >> 11) & 3u),
		static_cast<u8>((raw >> 13) & 3u),
		static_cast<u8>((raw >> 15) & 3u),
	};
	out.negate = ((raw >> 17) & 1u) != 0;
	out.absolute = source_index == 0 ? ((raw >> 29) & 1u) != 0 : ((raw >> 18) & 1u) != 0;
	return out;
}

std::string category_for(u32 opcode)
{
	if (opcode == 0x17 || opcode == 0x18 || opcode == 0x19 || opcode == 0x31 ||
	    opcode == 0x33 || opcode == 0x34 || opcode == 0x37)
	{
		return "texture";
	}
	if (opcode >= 0x40 && opcode <= 0x45)
	{
		return "control_flow";
	}
	if (opcode == 0x13 || opcode == 0x14 || (opcode >= 0x24 && opcode <= 0x2d) ||
	    opcode == 0x46 || opcode == 0x47)
	{
		return "pack";
	}
	if (opcode <= 0x47 && opcode != 0x30 && opcode != 0x32 && opcode != 0x3f)
	{
		return "arithmetic";
	}
	return "unknown";
}

} // namespace

FragmentProgramDecodeResult decode_fragment_program(std::span<const u8> bytes,
	                                                 u32 shader_control)
{
	FragmentProgramDecodeResult out;
	out.shader_control = shader_control;
	out.register_count = static_cast<u8>((shader_control >> 24) & 0xffu);
	out.depth_export = (shader_control & 0x0eu) != 0;
	out.exports_32bit = (shader_control & 0x40u) != 0;
	if (bytes.empty() || (bytes.size() % 16) != 0)
	{
		out.errors.emplace_back("fragment program byte count must be a non-zero multiple of 16");
		return out;
	}

	for (u32 slot = 0; slot < bytes.size() / 16;)
	{
		const u8* p = bytes.data() + slot * 16;
		FragmentInstructionIr inst;
		inst.slot = slot;
		const u32 raw_dest = read_le_word(p);
		const u32 d0 = decode_instruction_word(raw_dest);
		const u32 src0 = decode_instruction_word(read_le_word(p + 4));
		const u32 src1 = decode_instruction_word(read_le_word(p + 8));
		const u32 src2 = decode_instruction_word(read_le_word(p + 12));
		inst.raw_words = {raw_dest, read_le_word(p + 4), read_le_word(p + 8), read_le_word(p + 12)};
		inst.opcode = ((d0 >> 24) & 0x3fu) | (((src1 >> 31) & 1u) << 6);
		if (inst.opcode < kOpcodeNames.size() && inst.opcode <= 0x47 &&
		    inst.opcode != 0x30 && inst.opcode != 0x32 && inst.opcode != 0x3f &&
		    inst.opcode != 0x46 && inst.opcode != 0x47)
		{
			inst.known_opcode = true;
			inst.opcode_name = kOpcodeNames[inst.opcode];
		}
		else
		{
			inst.opcode_name = "UNSUPPORTED";
			std::ostringstream error;
			error << "fragment slot " << slot << " has unsupported opcode 0x"
			      << std::hex << inst.opcode;
			out.errors.push_back(error.str());
		}
		inst.category = category_for(inst.opcode);
		out.uses_texture |= inst.category == "texture";
		out.uses_control_flow |= inst.category == "control_flow";
		inst.end = (d0 & 1u) != 0;
		inst.destination = (d0 >> 1) & 0x3fu;
		inst.fp16_destination = ((d0 >> 7) & 1u) != 0;
		inst.set_condition = ((d0 >> 8) & 1u) != 0;
		inst.write_mask = static_cast<u8>((d0 >> 9) & 0xfu);
		inst.input_attribute = static_cast<u8>((d0 >> 13) & 0xfu);
		inst.texture_unit = static_cast<u8>((d0 >> 17) & 0xfu);
		inst.texture_expansion = ((d0 >> 21) & 1u) != 0;
		inst.precision = static_cast<u8>((d0 >> 22) & 3u);
		inst.no_destination = ((d0 >> 30) & 1u) != 0;
		inst.saturate = ((d0 >> 31) & 1u) != 0;
		inst.sources = {decode_source(src0, inst.input_attribute, 0),
		                decode_source(src1, inst.input_attribute, 1),
	                decode_source(src2, inst.input_attribute, 2)};
		for (u32 source = 0; source < inst.sources.size(); ++source)
		{
			if (inst.sources[source].type == FragmentRegisterType::invalid)
			{
				std::ostringstream error;
				error << "fragment slot " << slot << " source " << source << " has invalid register type 3";
				out.errors.push_back(error.str());
			}
		}
		inst.conditional = ((src0 >> 18) & 7u) != 7u;
		inst.has_constant_slot = has_constant_source(p);
		if (inst.has_constant_slot)
		{
			if (slot + 1 >= bytes.size() / 16)
			{
				out.errors.emplace_back("fragment instruction references a missing constant-data slot");
			}
			else
			{
				const u8* constant = bytes.data() + (slot + 1) * 16;
				for (u32 i = 0; i < 4; ++i)
				{
					inst.constant_words[i] = read_le_word(constant + i * 4);
				}
			}
		}
		out.writes_color |= !inst.no_destination && inst.destination == 0 && inst.write_mask != 0;
		out.instructions.push_back(std::move(inst));
		const bool end = out.instructions.back().end;
		slot += out.instructions.back().has_constant_slot ? 2u : 1u;
		if (end)
		{
			if (slot != bytes.size() / 16)
			{
				out.errors.emplace_back("fragment END bit precedes the captured program boundary");
			}
			break;
		}
	}
	if (out.instructions.empty() || !out.instructions.back().end)
	{
		out.errors.emplace_back("fragment program ends without the RPCS3 END bit");
	}
	out.valid = out.errors.empty();
	return out;
}

std::string fragment_program_ir_json(const FragmentProgramDecodeResult& decoded)
{
	std::ostringstream out;
	out << "{\"valid\":" << (decoded.valid ? "true" : "false")
	    << ",\"shader_control\":\"0x" << std::hex << decoded.shader_control << "\""
	    << ",\"register_count\":" << std::dec << u32(decoded.register_count)
	    << ",\"depth_export\":" << (decoded.depth_export ? "true" : "false")
	    << ",\"exports_32bit\":" << (decoded.exports_32bit ? "true" : "false")
	    << ",\"writes_color\":" << (decoded.writes_color ? "true" : "false")
	    << ",\"primary_color_register\":";
	if (decoded.writes_color) out << 0;
	else out << "null";
	out
	    << ",\"uses_texture\":" << (decoded.uses_texture ? "true" : "false")
	    << ",\"uses_control_flow\":" << (decoded.uses_control_flow ? "true" : "false")
	    << ",\"instructions\":[";
	for (std::size_t i = 0; i < decoded.instructions.size(); ++i)
	{
		if (i) out << ',';
		const auto& inst = decoded.instructions[i];
		out << "{\"slot\":" << inst.slot << ",\"raw\":[";
		for (u32 n = 0; n < 4; ++n)
		{
			if (n) out << ',';
			out << "\"0x" << std::hex << inst.raw_words[n] << "\"";
		}
		out << std::dec << "],\"opcode\":" << inst.opcode
		    << ",\"name\":\"" << inst.opcode_name << "\",\"category\":\"" << inst.category
		    << "\",\"known\":" << (inst.known_opcode ? "true" : "false")
		    << ",\"end\":" << (inst.end ? "true" : "false")
		    << ",\"destination\":" << inst.destination
		    << ",\"fp16_destination\":" << (inst.fp16_destination ? "true" : "false")
		    << ",\"no_destination\":" << (inst.no_destination ? "true" : "false")
		    << ",\"write_mask\":" << u32(inst.write_mask)
		    << ",\"set_condition\":" << (inst.set_condition ? "true" : "false")
		    << ",\"saturate\":" << (inst.saturate ? "true" : "false")
		    << ",\"precision\":" << u32(inst.precision)
		    << ",\"input_attribute\":" << u32(inst.input_attribute)
		    << ",\"input_attribute_name\":\"" << input_name(inst.input_attribute) << "\""
		    << ",\"texture_unit\":" << u32(inst.texture_unit)
		    << ",\"texture_expansion\":" << (inst.texture_expansion ? "true" : "false")
		    << ",\"conditional\":" << (inst.conditional ? "true" : "false")
		    << ",\"has_constant_slot\":" << (inst.has_constant_slot ? "true" : "false")
		    << ",\"constant_words\":[";
		for (u32 n = 0; n < 4; ++n)
		{
			if (n) out << ',';
			out << "\"0x" << std::hex << inst.constant_words[n] << "\"";
		}
		out << std::dec << "],\"sources\":[";
		for (u32 n = 0; n < inst.sources.size(); ++n)
		{
			if (n) out << ',';
			const auto& src = inst.sources[n];
			out << "{\"type\":\"" << register_type_name(src.type) << "\",\"index_valid\":"
			    << (src.index_valid ? "true" : "false") << ",\"index\":" << src.index
			    << ",\"fp16\":" << (src.fp16 ? "true" : "false") << ",\"swizzle\":["
			    << u32(src.swizzle[0]) << ',' << u32(src.swizzle[1]) << ',' << u32(src.swizzle[2]) << ','
			    << u32(src.swizzle[3]) << "],\"negate\":" << (src.negate ? "true" : "false")
			    << ",\"absolute\":" << (src.absolute ? "true" : "false") << '}';
		}
		out << "]}";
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
