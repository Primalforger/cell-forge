#include "disassembler.h"

#include <iomanip>
#include <sstream>

namespace cellforge::spu {
namespace {

std::string hex_value(u64 value, int width)
{
	std::ostringstream out;
	out << "0x" << std::hex << std::setw(width) << std::setfill('0') << value;
	return out.str();
}

std::string signed_hex(s32 value)
{
	std::ostringstream out;
	if (value < 0)
	{
		out << '-';
	}
	const u64 magnitude = value < 0 ? static_cast<u64>(-static_cast<s64>(value))
	                                : static_cast<u64>(value);
	out << "0x" << std::hex << magnitude;
	return out.str();
}

template <typename... Parts>
void append_parts(std::ostringstream& out, Parts&&... parts)
{
	((out << parts), ...);
}

bool is_four_operand(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::SELB:
	case SpuOpcode::SHUFB:
	case SpuOpcode::MPYA:
	case SpuOpcode::FNMS:
	case SpuOpcode::FMA:
	case SpuOpcode::FMS:
	case SpuOpcode::DFMA:
	case SpuOpcode::DFMS:
	case SpuOpcode::DFNMS:
	case SpuOpcode::DFNMA:
		return true;
	default:
		return false;
	}
}

bool is_no_operand(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::LNOP:
	case SpuOpcode::SYNC:
	case SpuOpcode::DSYNC:
	case SpuOpcode::STOPD:
	case SpuOpcode::IRET:
	case SpuOpcode::HBR:
	case SpuOpcode::NOP:
		return true;
	default:
		return false;
	}
}

bool is_i7_form(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::ROTI:
	case SpuOpcode::ROTMI:
	case SpuOpcode::ROTMAI:
	case SpuOpcode::SHLI:
	case SpuOpcode::ROTHI:
	case SpuOpcode::ROTHMI:
	case SpuOpcode::ROTMAHI:
	case SpuOpcode::SHLHI:
	case SpuOpcode::ROTQBYI:
	case SpuOpcode::ROTQMBYI:
	case SpuOpcode::SHLQBYI:
		return true;
	default:
		return false;
	}
}

bool is_i8_form(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::ORBI:
	case SpuOpcode::ANDBI:
	case SpuOpcode::XORBI:
	case SpuOpcode::CGTBI:
	case SpuOpcode::CLGTBI:
	case SpuOpcode::CEQBI:
		return true;
	default:
		return false;
	}
}

bool is_i10_form(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::ORI:
	case SpuOpcode::ORHI:
	case SpuOpcode::ANDI:
	case SpuOpcode::ANDHI:
	case SpuOpcode::SFI:
	case SpuOpcode::SFHI:
	case SpuOpcode::AI:
	case SpuOpcode::AHI:
	case SpuOpcode::STQD:
	case SpuOpcode::LQD:
	case SpuOpcode::XORI:
	case SpuOpcode::XORHI:
	case SpuOpcode::CGTI:
	case SpuOpcode::CGTHI:
	case SpuOpcode::HGTI:
	case SpuOpcode::CLGTI:
	case SpuOpcode::CLGTHI:
	case SpuOpcode::HLGTI:
	case SpuOpcode::MPYI:
	case SpuOpcode::MPYUI:
	case SpuOpcode::CEQI:
	case SpuOpcode::CEQHI:
	case SpuOpcode::HEQI:
		return true;
	default:
		return false;
	}
}

bool is_i16_form(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::IL:
	case SpuOpcode::ILH:
	case SpuOpcode::ILHU:
	case SpuOpcode::IOHL:
		return true;
	default:
		return false;
	}
}

bool is_branch_i16_form(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::BRZ:
	case SpuOpcode::BRNZ:
	case SpuOpcode::BRHZ:
	case SpuOpcode::BRHNZ:
	case SpuOpcode::BRA:
	case SpuOpcode::BRASL:
	case SpuOpcode::BR:
	case SpuOpcode::BRSL:
		return true;
	default:
		return false;
	}
}

bool is_absolute_i16_form(SpuOpcode op)
{
	return op == SpuOpcode::STQA || op == SpuOpcode::LQA;
}

bool is_two_operand(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::MFSPR:
	case SpuOpcode::MTSPR:
	case SpuOpcode::RDCH:
	case SpuOpcode::RCHCNT:
	case SpuOpcode::WRCH:
	case SpuOpcode::GB:
	case SpuOpcode::GBH:
	case SpuOpcode::GBB:
	case SpuOpcode::FSM:
	case SpuOpcode::FSMH:
	case SpuOpcode::FSMB:
	case SpuOpcode::FREST:
	case SpuOpcode::FRSQEST:
	case SpuOpcode::HGT:
	case SpuOpcode::CLZ:
	case SpuOpcode::XSWD:
	case SpuOpcode::XSHW:
	case SpuOpcode::CNTB:
	case SpuOpcode::XSBH:
	case SpuOpcode::CEQH:
	case SpuOpcode::CEQB:
	case SpuOpcode::HEQ:
	case SpuOpcode::CFLTS:
	case SpuOpcode::CFLTU:
	case SpuOpcode::CSFLT:
	case SpuOpcode::CUFLT:
	case SpuOpcode::FSCRRD:
	case SpuOpcode::FSCRWR:
	case SpuOpcode::FESD:
	case SpuOpcode::FRDS:
	case SpuOpcode::DFTSV:
		return true;
	default:
		return false;
	}
}

const char* channel_name(u32 channel)
{
	switch (channel)
	{
	case spuch::EVENT_STAT: return "EVENT_STAT";
	case spuch::EVENT_MASK_W: return "EVENT_MASK_W";
	case spuch::EVENT_ACK: return "EVENT_ACK";
	case spuch::SIG_NOTIFY_1: return "SIG_NOTIFY_1";
	case spuch::SIG_NOTIFY_2: return "SIG_NOTIFY_2";
	case spuch::DEC_W: return "DEC_W";
	case spuch::DEC_R: return "DEC_R";
	case spuch::EVENT_MASK_R: return "EVENT_MASK_R";
	case spuch::MACH_STAT: return "MACH_STAT";
	case spuch::SRR0_W: return "SRR0_W";
	case spuch::SRR0_R: return "SRR0_R";
	case spuch::MFC_LSA: return "MFC_LSA";
	case spuch::MFC_EAH: return "MFC_EAH";
	case spuch::MFC_EAL: return "MFC_EAL";
	case spuch::MFC_SIZE: return "MFC_SIZE";
	case spuch::MFC_TAGID: return "MFC_TAGID";
	case spuch::MFC_CMD: return "MFC_CMD";
	case spuch::MFC_WR_TAG_MASK: return "MFC_WR_TAG_MASK";
	case spuch::MFC_WR_TAG_UPDATE: return "MFC_WR_TAG_UPDATE";
	case spuch::MFC_RD_TAG_STAT: return "MFC_RD_TAG_STAT";
	case spuch::MFC_RD_LIST_STALL: return "MFC_RD_LIST_STALL";
	case spuch::MFC_WR_LIST_STALL_ACK: return "MFC_WR_LIST_STALL_ACK";
	case spuch::MFC_RD_ATOMIC_STAT: return "MFC_RD_ATOMIC_STAT";
	case spuch::OUT_MAILBOX: return "OUT_MAILBOX";
	case spuch::IN_MAILBOX: return "IN_MAILBOX";
	case spuch::OUT_INTR_MAILBOX: return "OUT_INTR_MAILBOX";
	default: return "UNKNOWN";
	}
}

std::string format_command(const MfcCommand& cmd)
{
	std::ostringstream out;
	out << "cmd=0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<u32>(cmd.cmd)
	    << " tag=" << std::dec << static_cast<u32>(cmd.tag)
	    << " size=0x" << std::hex << std::setw(4) << std::setfill('0') << cmd.size
	    << " lsa=" << hex_value(cmd.lsa, 8)
	    << " ea=" << hex_value((static_cast<u64>(cmd.eah) << 32) | cmd.eal, 16);
	return out.str();
}

std::string format_local_store(const SpuState& s)
{
	std::ostringstream out;
	const u32 start = s.pc >= 32 ? (s.pc - 32) & ~u32{0xf} : 0;
	for (u32 addr = start; addr < start + 64; addr += 16)
	{
		out << ' ' << hex_value(addr, 8) << ':';
		for (u32 offset = 0; offset < 16; offset += 4)
		{
			out << ' ' << hex_value(s.ls.read_word(addr + offset), 8);
		}
		out << '\n';
	}
	for (u32 base : {0x00000100u, 0x00000200u, 0x00000240u, 0x00000280u, 0x00002700u, 0x00002780u, 0x0000bec0u})
	{
		out << ' ' << hex_value(base, 8) << ':';
		for (u32 offset = 0; offset < 64; offset += 4)
		{
			out << ' ' << hex_value(s.ls.read_word((base + offset) & 0x3fff0u), 8);
		}
		out << '\n';
	}
	return out.str();
}

}

std::string spu_opcode_name(SpuOpcode op)
{
#define CELLFORGE_SPU_OPCODE_CASE(name)                                                            \
	case SpuOpcode::name:                                                                           \
		return #name
	switch (op)
	{
	CELLFORGE_SPU_OPCODE_CASE(UNK);
	CELLFORGE_SPU_OPCODE_CASE(STOP);
	CELLFORGE_SPU_OPCODE_CASE(LNOP);
	CELLFORGE_SPU_OPCODE_CASE(SYNC);
	CELLFORGE_SPU_OPCODE_CASE(DSYNC);
	CELLFORGE_SPU_OPCODE_CASE(MFSPR);
	CELLFORGE_SPU_OPCODE_CASE(RDCH);
	CELLFORGE_SPU_OPCODE_CASE(RCHCNT);
	CELLFORGE_SPU_OPCODE_CASE(SF);
	CELLFORGE_SPU_OPCODE_CASE(OR);
	CELLFORGE_SPU_OPCODE_CASE(BG);
	CELLFORGE_SPU_OPCODE_CASE(SFH);
	CELLFORGE_SPU_OPCODE_CASE(NOR);
	CELLFORGE_SPU_OPCODE_CASE(ABSDB);
	CELLFORGE_SPU_OPCODE_CASE(ROT);
	CELLFORGE_SPU_OPCODE_CASE(ROTM);
	CELLFORGE_SPU_OPCODE_CASE(ROTMA);
	CELLFORGE_SPU_OPCODE_CASE(SHL);
	CELLFORGE_SPU_OPCODE_CASE(ROTH);
	CELLFORGE_SPU_OPCODE_CASE(ROTHM);
	CELLFORGE_SPU_OPCODE_CASE(ROTMAH);
	CELLFORGE_SPU_OPCODE_CASE(SHLH);
	CELLFORGE_SPU_OPCODE_CASE(ROTI);
	CELLFORGE_SPU_OPCODE_CASE(ROTMI);
	CELLFORGE_SPU_OPCODE_CASE(ROTMAI);
	CELLFORGE_SPU_OPCODE_CASE(SHLI);
	CELLFORGE_SPU_OPCODE_CASE(ROTHI);
	CELLFORGE_SPU_OPCODE_CASE(ROTHMI);
	CELLFORGE_SPU_OPCODE_CASE(ROTMAHI);
	CELLFORGE_SPU_OPCODE_CASE(SHLHI);
	CELLFORGE_SPU_OPCODE_CASE(A);
	CELLFORGE_SPU_OPCODE_CASE(AND);
	CELLFORGE_SPU_OPCODE_CASE(CG);
	CELLFORGE_SPU_OPCODE_CASE(AH);
	CELLFORGE_SPU_OPCODE_CASE(NAND);
	CELLFORGE_SPU_OPCODE_CASE(AVGB);
	CELLFORGE_SPU_OPCODE_CASE(MTSPR);
	CELLFORGE_SPU_OPCODE_CASE(WRCH);
	CELLFORGE_SPU_OPCODE_CASE(BIZ);
	CELLFORGE_SPU_OPCODE_CASE(BINZ);
	CELLFORGE_SPU_OPCODE_CASE(BIHZ);
	CELLFORGE_SPU_OPCODE_CASE(BIHNZ);
	CELLFORGE_SPU_OPCODE_CASE(STOPD);
	CELLFORGE_SPU_OPCODE_CASE(STQX);
	CELLFORGE_SPU_OPCODE_CASE(BI);
	CELLFORGE_SPU_OPCODE_CASE(BISL);
	CELLFORGE_SPU_OPCODE_CASE(IRET);
	CELLFORGE_SPU_OPCODE_CASE(BISLED);
	CELLFORGE_SPU_OPCODE_CASE(HBR);
	CELLFORGE_SPU_OPCODE_CASE(GB);
	CELLFORGE_SPU_OPCODE_CASE(GBH);
	CELLFORGE_SPU_OPCODE_CASE(GBB);
	CELLFORGE_SPU_OPCODE_CASE(FSM);
	CELLFORGE_SPU_OPCODE_CASE(FSMH);
	CELLFORGE_SPU_OPCODE_CASE(FSMB);
	CELLFORGE_SPU_OPCODE_CASE(FREST);
	CELLFORGE_SPU_OPCODE_CASE(FRSQEST);
	CELLFORGE_SPU_OPCODE_CASE(LQX);
	CELLFORGE_SPU_OPCODE_CASE(ROTQBYBI);
	CELLFORGE_SPU_OPCODE_CASE(ROTQMBYBI);
	CELLFORGE_SPU_OPCODE_CASE(SHLQBYBI);
	CELLFORGE_SPU_OPCODE_CASE(CBX);
	CELLFORGE_SPU_OPCODE_CASE(CHX);
	CELLFORGE_SPU_OPCODE_CASE(CWX);
	CELLFORGE_SPU_OPCODE_CASE(CDX);
	CELLFORGE_SPU_OPCODE_CASE(ROTQBI);
	CELLFORGE_SPU_OPCODE_CASE(ROTQMBI);
	CELLFORGE_SPU_OPCODE_CASE(SHLQBI);
	CELLFORGE_SPU_OPCODE_CASE(ROTQBY);
	CELLFORGE_SPU_OPCODE_CASE(ROTQMBY);
	CELLFORGE_SPU_OPCODE_CASE(SHLQBY);
	CELLFORGE_SPU_OPCODE_CASE(ORX);
	CELLFORGE_SPU_OPCODE_CASE(CBD);
	CELLFORGE_SPU_OPCODE_CASE(CHD);
	CELLFORGE_SPU_OPCODE_CASE(CWD);
	CELLFORGE_SPU_OPCODE_CASE(CDD);
	CELLFORGE_SPU_OPCODE_CASE(ROTQBII);
	CELLFORGE_SPU_OPCODE_CASE(ROTQMBII);
	CELLFORGE_SPU_OPCODE_CASE(SHLQBII);
	CELLFORGE_SPU_OPCODE_CASE(ROTQBYI);
	CELLFORGE_SPU_OPCODE_CASE(ROTQMBYI);
	CELLFORGE_SPU_OPCODE_CASE(SHLQBYI);
	CELLFORGE_SPU_OPCODE_CASE(NOP);
	CELLFORGE_SPU_OPCODE_CASE(CGT);
	CELLFORGE_SPU_OPCODE_CASE(XOR);
	CELLFORGE_SPU_OPCODE_CASE(CGTH);
	CELLFORGE_SPU_OPCODE_CASE(EQV);
	CELLFORGE_SPU_OPCODE_CASE(CGTB);
	CELLFORGE_SPU_OPCODE_CASE(SUMB);
	CELLFORGE_SPU_OPCODE_CASE(HGT);
	CELLFORGE_SPU_OPCODE_CASE(CLZ);
	CELLFORGE_SPU_OPCODE_CASE(XSWD);
	CELLFORGE_SPU_OPCODE_CASE(XSHW);
	CELLFORGE_SPU_OPCODE_CASE(CNTB);
	CELLFORGE_SPU_OPCODE_CASE(XSBH);
	CELLFORGE_SPU_OPCODE_CASE(CLGT);
	CELLFORGE_SPU_OPCODE_CASE(ANDC);
	CELLFORGE_SPU_OPCODE_CASE(FCGT);
	CELLFORGE_SPU_OPCODE_CASE(DFCGT);
	CELLFORGE_SPU_OPCODE_CASE(FA);
	CELLFORGE_SPU_OPCODE_CASE(FS);
	CELLFORGE_SPU_OPCODE_CASE(FM);
	CELLFORGE_SPU_OPCODE_CASE(CLGTH);
	CELLFORGE_SPU_OPCODE_CASE(ORC);
	CELLFORGE_SPU_OPCODE_CASE(FCMGT);
	CELLFORGE_SPU_OPCODE_CASE(DFCMGT);
	CELLFORGE_SPU_OPCODE_CASE(DFA);
	CELLFORGE_SPU_OPCODE_CASE(DFS);
	CELLFORGE_SPU_OPCODE_CASE(DFM);
	CELLFORGE_SPU_OPCODE_CASE(CLGTB);
	CELLFORGE_SPU_OPCODE_CASE(HLGT);
	CELLFORGE_SPU_OPCODE_CASE(DFMA);
	CELLFORGE_SPU_OPCODE_CASE(DFMS);
	CELLFORGE_SPU_OPCODE_CASE(DFNMS);
	CELLFORGE_SPU_OPCODE_CASE(DFNMA);
	CELLFORGE_SPU_OPCODE_CASE(CEQ);
	CELLFORGE_SPU_OPCODE_CASE(MPYHHU);
	CELLFORGE_SPU_OPCODE_CASE(ADDX);
	CELLFORGE_SPU_OPCODE_CASE(SFX);
	CELLFORGE_SPU_OPCODE_CASE(CGX);
	CELLFORGE_SPU_OPCODE_CASE(BGX);
	CELLFORGE_SPU_OPCODE_CASE(MPYHHA);
	CELLFORGE_SPU_OPCODE_CASE(MPYHHAU);
	CELLFORGE_SPU_OPCODE_CASE(FSCRRD);
	CELLFORGE_SPU_OPCODE_CASE(FESD);
	CELLFORGE_SPU_OPCODE_CASE(FRDS);
	CELLFORGE_SPU_OPCODE_CASE(FSCRWR);
	CELLFORGE_SPU_OPCODE_CASE(DFTSV);
	CELLFORGE_SPU_OPCODE_CASE(FCEQ);
	CELLFORGE_SPU_OPCODE_CASE(DFCEQ);
	CELLFORGE_SPU_OPCODE_CASE(MPY);
	CELLFORGE_SPU_OPCODE_CASE(MPYH);
	CELLFORGE_SPU_OPCODE_CASE(MPYHH);
	CELLFORGE_SPU_OPCODE_CASE(MPYS);
	CELLFORGE_SPU_OPCODE_CASE(CEQH);
	CELLFORGE_SPU_OPCODE_CASE(FCMEQ);
	CELLFORGE_SPU_OPCODE_CASE(DFCMEQ);
	CELLFORGE_SPU_OPCODE_CASE(MPYU);
	CELLFORGE_SPU_OPCODE_CASE(CEQB);
	CELLFORGE_SPU_OPCODE_CASE(FI);
	CELLFORGE_SPU_OPCODE_CASE(HEQ);
	CELLFORGE_SPU_OPCODE_CASE(CFLTS);
	CELLFORGE_SPU_OPCODE_CASE(CFLTU);
	CELLFORGE_SPU_OPCODE_CASE(CSFLT);
	CELLFORGE_SPU_OPCODE_CASE(CUFLT);
	CELLFORGE_SPU_OPCODE_CASE(BRZ);
	CELLFORGE_SPU_OPCODE_CASE(STQA);
	CELLFORGE_SPU_OPCODE_CASE(BRNZ);
	CELLFORGE_SPU_OPCODE_CASE(BRHZ);
	CELLFORGE_SPU_OPCODE_CASE(BRHNZ);
	CELLFORGE_SPU_OPCODE_CASE(STQR);
	CELLFORGE_SPU_OPCODE_CASE(BRA);
	CELLFORGE_SPU_OPCODE_CASE(LQA);
	CELLFORGE_SPU_OPCODE_CASE(BRASL);
	CELLFORGE_SPU_OPCODE_CASE(BR);
	CELLFORGE_SPU_OPCODE_CASE(FSMBI);
	CELLFORGE_SPU_OPCODE_CASE(BRSL);
	CELLFORGE_SPU_OPCODE_CASE(LQR);
	CELLFORGE_SPU_OPCODE_CASE(IL);
	CELLFORGE_SPU_OPCODE_CASE(ILHU);
	CELLFORGE_SPU_OPCODE_CASE(ILH);
	CELLFORGE_SPU_OPCODE_CASE(IOHL);
	CELLFORGE_SPU_OPCODE_CASE(ORI);
	CELLFORGE_SPU_OPCODE_CASE(ORHI);
	CELLFORGE_SPU_OPCODE_CASE(ORBI);
	CELLFORGE_SPU_OPCODE_CASE(SFI);
	CELLFORGE_SPU_OPCODE_CASE(SFHI);
	CELLFORGE_SPU_OPCODE_CASE(ANDI);
	CELLFORGE_SPU_OPCODE_CASE(ANDHI);
	CELLFORGE_SPU_OPCODE_CASE(ANDBI);
	CELLFORGE_SPU_OPCODE_CASE(AI);
	CELLFORGE_SPU_OPCODE_CASE(AHI);
	CELLFORGE_SPU_OPCODE_CASE(STQD);
	CELLFORGE_SPU_OPCODE_CASE(LQD);
	CELLFORGE_SPU_OPCODE_CASE(XORI);
	CELLFORGE_SPU_OPCODE_CASE(XORHI);
	CELLFORGE_SPU_OPCODE_CASE(XORBI);
	CELLFORGE_SPU_OPCODE_CASE(CGTI);
	CELLFORGE_SPU_OPCODE_CASE(CGTHI);
	CELLFORGE_SPU_OPCODE_CASE(CGTBI);
	CELLFORGE_SPU_OPCODE_CASE(HGTI);
	CELLFORGE_SPU_OPCODE_CASE(CLGTI);
	CELLFORGE_SPU_OPCODE_CASE(CLGTHI);
	CELLFORGE_SPU_OPCODE_CASE(CLGTBI);
	CELLFORGE_SPU_OPCODE_CASE(HLGTI);
	CELLFORGE_SPU_OPCODE_CASE(MPYI);
	CELLFORGE_SPU_OPCODE_CASE(MPYUI);
	CELLFORGE_SPU_OPCODE_CASE(CEQI);
	CELLFORGE_SPU_OPCODE_CASE(CEQHI);
	CELLFORGE_SPU_OPCODE_CASE(CEQBI);
	CELLFORGE_SPU_OPCODE_CASE(HEQI);
	CELLFORGE_SPU_OPCODE_CASE(HBRA);
	CELLFORGE_SPU_OPCODE_CASE(HBRR);
	CELLFORGE_SPU_OPCODE_CASE(ILA);
	CELLFORGE_SPU_OPCODE_CASE(SELB);
	CELLFORGE_SPU_OPCODE_CASE(SHUFB);
	CELLFORGE_SPU_OPCODE_CASE(MPYA);
	CELLFORGE_SPU_OPCODE_CASE(FNMS);
	CELLFORGE_SPU_OPCODE_CASE(FMA);
	CELLFORGE_SPU_OPCODE_CASE(FMS);
	}
	return "UNK";
#undef CELLFORGE_SPU_OPCODE_CASE
}

std::string spu_disassemble(std::uint32_t word, std::uint32_t pc)
{
	const SpuInstruction inst = spu_decode(word);
	std::ostringstream out;
	out << spu_opcode_name(inst.op);

	if (inst.op == SpuOpcode::STOP)
	{
		append_parts(out, " signal=", hex_value(inst.raw & 0x3fffu, 4));
	}
	else if (inst.op == SpuOpcode::SYNC)
	{
		append_parts(out, " c=", inst.c ? 1 : 0);
	}
	else if (inst.op == SpuOpcode::ILA)
	{
		append_parts(out, ' ', 'r', inst.rt, ',', hex_value(inst.i18u, 5));
	}
	else if (is_branch_i16_form(inst.op))
	{
		append_parts(out, " target=", hex_value(spu_branch_target(pc, inst.i16u), 8),
		             " disp=", signed_hex(inst.si16));
	}
	else if (is_absolute_i16_form(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ',', hex_value((inst.i16u << 4) & 0x3fff0u, 8));
	}
	else if (is_i16_form(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ',', hex_value(inst.i16u, 4));
	}
	else if (is_i10_form(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ",r", inst.ra, ',', signed_hex(inst.si10));
	}
	else if (is_i8_form(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ",r", inst.ra, ',', hex_value(inst.i8u, 2));
	}
	else if (is_i7_form(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ",r", inst.ra, ',', hex_value(inst.i7u, 2));
	}
	else if (inst.op == SpuOpcode::RDCH || inst.op == SpuOpcode::RCHCNT ||
	         inst.op == SpuOpcode::WRCH)
	{
		append_parts(out, ' ', 'r', inst.rt, ",ch=", inst.ra, '(', channel_name(inst.ra), ')');
	}
	else if (inst.op == SpuOpcode::MFSPR || inst.op == SpuOpcode::MTSPR)
	{
		append_parts(out, ' ', 'r', inst.rt, ",spr=", inst.ra);
	}
	else if (is_four_operand(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt4, ",r", inst.ra, ",r", inst.rb, ",r", inst.rt);
	}
	else if (is_two_operand(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ",r", inst.ra);
	}
	else if (!is_no_operand(inst.op))
	{
		append_parts(out, ' ', 'r', inst.rt, ",r", inst.ra, ",r", inst.rb);
	}

	append_parts(out, " raw=", hex_value(word, 8));
	return out.str();
}

std::string spu_state_dump(const SpuState& s, std::size_t instruction_count)
{
	std::ostringstream out;
	out << "spu state: status=" << hex_value(s.status, 8) << " npc=" << hex_value(s.npc, 8)
	    << " halted=" << std::dec << (s.halted ? 1 : 0) << " illegal=" << (s.illegal ? 1 : 0)
	    << " illegal_pc=" << hex_value(s.illegal_pc, 8) << " signal="
	    << hex_value(s.signal_code, 8) << '\n';
	out << "pc=" << hex_value(s.pc, 8) << " lr=" << hex_value(s.srr0, 8)
	    << " sp=" << hex_value(s.r[1].u32(3), 8) << " srr0=" << hex_value(s.srr0, 8)
	    << " interrupt_enabled=" << std::dec << (s.interrupt_enabled ? 1 : 0) << '\n';

	out << "gprs:\n";
	for (std::size_t i = 0; i < s.r.size(); ++i)
	{
		out << " r" << std::dec << i << '=' << hex_value(s.r[i].u32(0), 8) << '/'
		    << hex_value(s.r[i].u32(1), 8) << '/' << hex_value(s.r[i].u32(2), 8) << '/'
		    << hex_value(s.r[i].u32(3), 8);
		out << ((i % 2 == 1) ? '\n' : ' ');
	}

	out << "local store: bytes=" << std::dec << spu_ls_size << " base=0x00000000\n";
	out << format_local_store(s);

	out << "channels: event_status=" << hex_value(s.event_status, 8)
	    << " event_mask=" << hex_value(s.event_mask, 8)
	    << " event_count=" << std::dec << (s.event_count ? 1 : 0)
	    << " sig_notify_1=" << hex_value(s.sig_notify_1, 8) << '/'
	    << (s.sig_notify_1_ready ? 1 : 0) << " sig_notify_2=" << hex_value(s.sig_notify_2, 8)
	    << '/' << (s.sig_notify_2_ready ? 1 : 0) << " dec=" << hex_value(s.read_dec(), 8)
	    << " dec_frozen=" << std::dec << (s.dec_frozen ? 1 : 0) << '\n';
	out << "mfc: " << format_command(s.mfc_param) << " valid=" << std::dec
	    << (s.mfc_param_valid ? 1 : 0) << '\n';
	out << "tags: mask=" << hex_value(s.mfc_tag_mask, 8) << " update=" << std::dec
	    << s.mfc_tag_update << " completed=" << hex_value(s.mfc_tag_completed, 8)
	    << " status=" << hex_value(s.mfc_tag_stat, 8) << " valid=" << std::dec
	    << (s.mfc_tag_stat_valid ? 1 : 0) << '\n';
	out << "atomic=" << hex_value(s.mfc_atomic_stat, 8) << " valid=" << std::dec
	    << (s.mfc_atomic_stat_valid ? 1 : 0) << " in_mbox=" << std::dec << s.in_mbox_count
	    << "/4 out_mbox=" << s.out_mbox_count << "/1 intr_mbox=" << s.out_intr_mbox_count << "/1\n";

	out << "dma queues: model=synchronous pending=0\n";
	out << " mfc: " << format_command(s.mfc_param) << '\n';
	out << " prxy: " << format_command(s.mfc_prxy_cmd) << " write_state=" << hex_value(s.mfc_prxy_write_state, 2) << '\n';
	out << " stalled=" << std::dec << (s.mfc_list_stalled ? 1 : 0)
	    << " stall_stat_valid=" << (s.mfc_stall_stat_valid ? 1 : 0)
	    << " bytes_left=" << hex_value(s.mfc_stall_bytes_left, 8) << '\n';
	if (s.mfc_list_stalled)
	{
		out << " stall: " << format_command(s.mfc_stall_cmd)
		    << " ea=" << hex_value(s.mfc_stall_ea, 8)
		    << " lsa=" << hex_value(s.mfc_stall_lsa, 8) << '\n';
	}

	out << "instructions:\n";
	for (std::size_t i = 0; i < instruction_count; ++i)
	{
		const u32 address = (s.pc + static_cast<u32>(i) * 4u) & 0x3ffffu;
		const u32 word = s.ls.read_word(address);
		out << ' ' << hex_value(address, 8) << ": " << hex_value(word, 8) << ' '
		    << spu_disassemble(word, address) << '\n';
	}
	return out.str();
}

}
