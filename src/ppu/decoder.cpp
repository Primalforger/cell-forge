#pragma once

#include "decoder.h"

namespace cellforge::ppu {

// Decode one 32-bit big-endian instruction word into a PpuInstruction.
//
// Opcode tables and field positions follow RPCS3's `ppu_opcode_t` /
// `ppu_decoder` exactly (PPUOpcodes.h). Primary opcode is bits 26..31 of the
// raw word; X/XL/FP forms select on the XO field (bits 1..10 shifted), MD-form
// on bits 1..4, DS-form on bits 0..1.
PpuInstruction ppu_decode(u32 w)
{
	PpuInstruction i;
	i.raw = w;

	const u32 primary = w >> 26;

	// ---- Common field extraction (MSB-index → LSB shift) -------------------

	// rd/rs/rt and frd/frs: bits 6..10 (MSB) = LSB bits 21..25.
	const u32 rd = (w >> 21) & 0x1f;
	// ra/fra: bits 11..15 (MSB) = LSB bits 16..20.
	const u32 ra = (w >> 16) & 0x1f;
	// rb/frb: bits 16..20 (MSB) = LSB bits 11..15.
	const u32 rb = (w >> 11) & 0x1f;
	// frc: bits 21..25 (MSB) = LSB bits 6..10.
	const u32 frc = (w >> 6) & 0x1f;

	i.rd = rd;
	i.rs = rd;
	i.rt = rd;
	i.ra = ra;
	i.rb = rb;
	i.frd = rd;
	i.frs = rd;
	i.fra = ra;
	i.frb = rb;
	i.frc = frc;

	i.lk = (w >> 0) & 1;
	i.aa = (w >> 1) & 1;
	i.rc0 = (w >> 0) & 1;

	switch (primary)
	{
	case 0x02: // TDI
	case 0x03: // TWI
	case 0x07: // MULLI       (D-form: rd, ra, simm16)
	case 0x08: // SUBFIC
	case 0x0c: // ADDIC
	case 0x0d: // ADDIC.
	case 0x0e: // ADDI
	case 0x0f: // ADDIS
		i.simm16 = sext64(s64(w & 0xffff), 16);
		i.op = primary == 0x02 ? PpuOpcode::TDI :
		       primary == 0x03 ? PpuOpcode::TWI :
		       primary == 0x07 ? PpuOpcode::MULLI :
		       primary == 0x08 ? PpuOpcode::SUBFIC :
		       primary == 0x0c ? PpuOpcode::ADDIC :
		       primary == 0x0d ? PpuOpcode::ADDIC :
		       primary == 0x0e ? PpuOpcode::ADDI :
		                         PpuOpcode::ADDIS;
		if (primary == 0x0d)
		{
			i.rc0 = true;
		}
		else if (primary == 0x0c)
		{
			i.rc0 = false;
		}
		if (primary == 0x02 || primary == 0x03)
		{
			i.bo = (w >> 21) & 0x1f; // TO field: bits 6..10 (MSB)
			i.uimm16 = w & 0xffff;
		}
		break;

	case 0x0a: // CMPLI
	case 0x0b: // CMPI       (D-form: crfd, l10, ra, imm)
		i.uimm16 = w & 0xffff;
		i.simm16 = sext64(s64(w & 0xffff), 16);
		i.crfd = (w >> 23) & 7;
		i.l10 = (w >> 21) & 1;
		i.op = primary == 0x0a ? PpuOpcode::CMPLI : PpuOpcode::CMPI;
		break;

	case 0x10: // BC
		i.bo = (w >> 21) & 0x1f;  // bits 6..10 (MSB)
		i.bi = (w >> 16) & 0x1f; // bits 11..15 (MSB)
		i.bd = sext64(s64((w >> 2) & 0x3fff), 14) << 2;
		i.op = PpuOpcode::BC;
		break;

	case 0x11: // SC
		i.lev = (w >> 5) & 0x7f; // bits 20..26 (MSB) �+' LSB 5..11
		i.op = PpuOpcode::SC;
		break;

	case 0x04: // VX-form
		i.xo = w & 0x7ff;
		switch (i.xo)
		{
		case 0x4c4: i.op = PpuOpcode::VXOR; break;
		case 0x484: i.op = PpuOpcode::VOR; break;
		case 0x000: i.op = PpuOpcode::VADDUBM; break;
		case 0x400: i.op = PpuOpcode::VSUBUBM; break;
		case 0x600: i.op = PpuOpcode::VSUBUBS; break;
		case 0x700: i.op = PpuOpcode::VSUBSBS; break;
		case 0x648: i.op = PpuOpcode::VSUM4SHS; break;
		case 0x38c: i.op = PpuOpcode::VSPLTISW; break;
		case 0x34a: i.op = PpuOpcode::VCFSX; break;
		case 0x104: i.op = PpuOpcode::VSLB; break;
		case 0x40c: i.op = PpuOpcode::VSLO; break;
		case 0x184: i.op = PpuOpcode::VSLW; break;
		case 0x28c: i.op = PpuOpcode::VSPLTW; break;
		case 0x00a: i.op = PpuOpcode::VADDFP; break;
		case 0x14a: i.op = PpuOpcode::VRSQRTEFP; break;
		case 0x08c: i.op = PpuOpcode::VMRGHW; break;
		case 0x18c: i.op = PpuOpcode::VMRGLW; break;
		case 0x10a: i.op = PpuOpcode::VREFP; break;
		case 0x18e: i.op = PpuOpcode::VPKSHSS; break;
		case 0x00c: i.op = PpuOpcode::VMRGHB; break;
		case 0x208: i.op = PpuOpcode::VMULEUB; break;
		case 0x604: i.op = PpuOpcode::MFVSCR; break;
		case 0x644: i.op = PpuOpcode::MTVSCR; break;
		case 0x04a: i.op = PpuOpcode::VSUBFP; break;
		case 0x044: case 0x444: i.op = PpuOpcode::VANDC; break;
		case 0x0c6: case 0x4c6: i.op = PpuOpcode::VCMPEQFP; break;
		case 0x2c6: case 0x6c6: i.op = PpuOpcode::VCMPGTFP; break;
		default:
			if ((i.xo & 0x3f) == 0x2c)
			{
				i.op = PpuOpcode::VSLDOI;
			}
			else if ((i.xo & 0x3f) == 0x2e)
			{
				i.op = PpuOpcode::VMADDFP;
			}
			else if ((i.xo & 0x3f) == 0x2f)
			{
				i.op = PpuOpcode::VNMSUBFP;
			}
			else if ((i.xo & 0x3f) == 0x2a)
			{
				i.op = PpuOpcode::VSEL;
			}
			else if ((i.xo & 0x3f) == 0x2b)
			{
				i.op = PpuOpcode::VPERM;
			}
			else
			{
				i.op = PpuOpcode::UNK;
			}
			break;
		}
		break;

	case 0x12: // B
		i.li = sext64(s64((w >> 2) & 0xffffff), 24) << 2;
		i.op = PpuOpcode::B;
		break;

	case 0x14: // RLWIMI
	case 0x15: // RLWINM
	case 0x17: // RLWNM
		i.sh32 = (w >> 11) & 0x1f;
		i.mb32 = (w >> 6) & 0x1f;
		i.me32 = (w >> 1) & 0x1f;
		i.op = primary == 0x14 ? PpuOpcode::RLWIMI :
		       primary == 0x15 ? PpuOpcode::RLWINM :
		                         PpuOpcode::RLWNM;
		break;

	case 0x18: // ORI
	case 0x19: // ORIS
	case 0x1a: // XORI
	case 0x1b: // XORIS
	case 0x1c: // ANDI.
	case 0x1d: // ANDIS.
		i.uimm16 = w & 0xffff;
		i.op = primary == 0x18 ? PpuOpcode::ORI :
		       primary == 0x19 ? PpuOpcode::ORIS :
		       primary == 0x1a ? PpuOpcode::XORI :
		       primary == 0x1b ? PpuOpcode::XORIS :
		       primary == 0x1c ? PpuOpcode::ANDI :
		                         PpuOpcode::ANDIS;
		break;

	case 0x1e: // MD-form (RLD*)
		i.sh64 = ((w >> 1) & 1) << 5 | ((w >> 11) & 0x1f);
		i.mbe = ((w >> 5) & 1) << 5 | ((w >> 6) & 0x1f);
		i.mdxo = (w >> 1) & 0xf;
		switch (i.mdxo)
		{
		case 0: case 1: i.op = PpuOpcode::RLDICL; break;
		case 2: case 3: i.op = PpuOpcode::RLDICR; break;
		case 4: case 5: i.op = PpuOpcode::RLDIC; break;
		case 6: case 7: i.op = PpuOpcode::RLDIMI; break;
		case 8: i.op = PpuOpcode::RLDCL; break;
		case 9: i.op = PpuOpcode::RLDCR; break;
		default: i.op = PpuOpcode::UNK; break;
		}
		break;

	case 0x1f: // X-form
		i.xo = (w >> 1) & 0x3ff;
		i.oe = (w >> 10) & 1; // bit 21 (MSB) = XO bit 0x200
		i.rc0 = (w >> 0) & 1;
		i.l10 = (w >> 21) & 1;
		i.l11 = (w >> 20) & 1;
		i.crfd = (w >> 23) & 7;
		i.crfs = (w >> 18) & 7;
		i.crba = (w >> 16) & 0x1f;
		i.crbb = (w >> 11) & 0x1f;
		i.crbd = (w >> 21) & 0x1f;
		switch (i.xo)
		{
		case 0x000: i.op = PpuOpcode::CMP; break;
		case 0x004: i.op = PpuOpcode::TW; i.bo = (w >> 21) & 0x1f; break;
		case 0x008: i.op = PpuOpcode::SUBFC;  break;
		case 0x009: i.op = PpuOpcode::MULHDU; break;
		case 0x00a: i.op = PpuOpcode::ADDC;  break;
		case 0x00b: i.op = PpuOpcode::MULHWU; break;
		case 0x013: i.op = i.l11 ? PpuOpcode::MFOCRF : PpuOpcode::MFCR; i.crm = (w >> 12) & 0xff; break;
		case 0x014: i.op = PpuOpcode::LWARX; break;
		case 0x015: i.op = PpuOpcode::LDX; break;
		case 0x017: i.op = PpuOpcode::LWZX; break;
		case 0x018: i.op = PpuOpcode::SLW; break;
		case 0x01a: i.op = PpuOpcode::CNTLZW; break;
		case 0x01b: i.op = PpuOpcode::SLD; break;
		case 0x01c: i.op = PpuOpcode::AND; break;
		case 0x020: i.op = PpuOpcode::CMPL; break;
		case 0x028: i.op = PpuOpcode::SUBF;  break;
		case 0x035: i.op = PpuOpcode::LDUX; break;
		case 0x036: i.op = PpuOpcode::DCBST; break;
		case 0x037: i.op = PpuOpcode::LWZUX; break;
		case 0x03a: i.op = PpuOpcode::CNTLZD; break;
		case 0x03c: i.op = PpuOpcode::ANDC; break;
		case 0x044: i.op = PpuOpcode::TD; i.bo = (w >> 21) & 0x1f; break;
		case 0x049: i.op = PpuOpcode::MULHD; break;
		case 0x04b: i.op = PpuOpcode::MULHW; break;
		case 0x054: i.op = PpuOpcode::LDARX; break;
		case 0x056: i.op = PpuOpcode::DCBF; break;
		case 0x057: i.op = PpuOpcode::LBZX; break;
		case 0x067: i.op = PpuOpcode::LVX; break;
		case 0x207: i.op = PpuOpcode::LVLX; break;
		case 0x227: i.op = PpuOpcode::LVRX; break;
		case 0x287: i.op = PpuOpcode::STVLX; break;
		case 0x2a7: i.op = PpuOpcode::STVRX; break;
		case 0x307: i.op = PpuOpcode::LVLX; break;
		case 0x327: i.op = PpuOpcode::LVRX; break;
		case 0x387: i.op = PpuOpcode::STVLX; break;
		case 0x3a7: i.op = PpuOpcode::STVRX; break;
		case 0x0c7: i.op = PpuOpcode::STVEWX; break;
		case 0x068: i.op = PpuOpcode::NEG;  break;
		case 0x077: i.op = PpuOpcode::LBZUX; break;
		case 0x07c: i.op = PpuOpcode::NOR; break;
		case 0x088: i.op = PpuOpcode::SUBFE;  break;
		case 0x08a: i.op = PpuOpcode::ADDE;  break;
		case 0x090: i.op = ((w >> 20) & 1) ? PpuOpcode::MTOCRF : PpuOpcode::MTCRF; i.crm = (w >> 12) & 0xff; i.l11 = (w >> 20) & 1; break;
		case 0x095: i.op = PpuOpcode::STDX; break;
		case 0x096: i.op = PpuOpcode::STWCX; break;
		case 0x097: i.op = PpuOpcode::STWX; break;
		case 0x0b5: i.op = PpuOpcode::STDUX; break;
		case 0x0b7: i.op = PpuOpcode::STWUX; break;
		case 0x0c8: i.op = PpuOpcode::SUBFZE;  break;
		case 0x0ca: i.op = PpuOpcode::ADDZE;  break;
		case 0x0d6: i.op = PpuOpcode::STDCX; break;
		case 0x0d7: i.op = PpuOpcode::STBX; break;
		case 0x0e7: i.op = PpuOpcode::STVX; break;
		case 0x0e8: i.op = PpuOpcode::SUBFME;  break;
		case 0x0e9: i.op = PpuOpcode::MULLD;  break;
		case 0x0ea: i.op = PpuOpcode::ADDME;  break;
		case 0x0eb: i.op = PpuOpcode::MULLW;  break;
		case 0x0f6: i.op = PpuOpcode::DCBTST; break;
		case 0x0f7: i.op = PpuOpcode::STBUX; break;
		case 0x10a: i.op = PpuOpcode::ADD;  break;
		case 0x116: i.op = PpuOpcode::DCBT; break;
		case 0x117: i.op = PpuOpcode::LHZX; break;
		case 0x11c: i.op = PpuOpcode::EQV; break;
		case 0x137: i.op = PpuOpcode::LHZUX; break;
		case 0x13c: i.op = PpuOpcode::XOR; break;
		case 0x153: i.op = PpuOpcode::MFSPR; i.spr = (w >> 11) & 0x3ff; break;
		case 0x155: i.op = PpuOpcode::LWAX; break;
		case 0x157: i.op = PpuOpcode::LHAX; break;
		case 0x173: i.op = PpuOpcode::MFTB; i.spr = (w >> 11) & 0x3ff; break;
		case 0x175: i.op = PpuOpcode::LWAUX; break;
		case 0x177: i.op = PpuOpcode::LHAUX; break;
		case 0x197: i.op = PpuOpcode::STHX; break;
		case 0x19c: i.op = PpuOpcode::ORC; break;
		case 0x1b7: i.op = PpuOpcode::STHUX; break;
		case 0x1bc: i.op = PpuOpcode::OR; break;
		case 0x1c9: i.op = PpuOpcode::DIVDU;  break;
		case 0x1cb: i.op = PpuOpcode::DIVWU;  break;
		case 0x1d3: i.op = PpuOpcode::MTSPR; i.spr = (w >> 11) & 0x3ff; break;
		case 0x1d6: i.op = PpuOpcode::DCBI; break;
		case 0x1dc: i.op = PpuOpcode::NAND; break;
		case 0x1e9: i.op = PpuOpcode::DIVD;  break;
		case 0x1eb: i.op = PpuOpcode::DIVW;  break;
		case 0x208: i.op = PpuOpcode::SUBFC;  break;
		case 0x20a: i.op = PpuOpcode::ADDC;  break;
		case 0x214: i.op = PpuOpcode::LDBRX; break;
		case 0x215: i.op = PpuOpcode::LSWX; break;
		case 0x216: i.op = PpuOpcode::LWBRX; break;
		case 0x217: i.op = PpuOpcode::LFSX; break;
		case 0x218: i.op = PpuOpcode::SRW; break;
		case 0x21b: i.op = PpuOpcode::SRD; break;
		case 0x228: i.op = PpuOpcode::SUBF;  break;
		case 0x237: i.op = PpuOpcode::LFSUX; break;
		case 0x255: i.op = PpuOpcode::LSWI; break;
		case 0x256: i.op = PpuOpcode::SYNC; break;
		case 0x257: i.op = PpuOpcode::LFDX; break;
		case 0x268: i.op = PpuOpcode::NEG;  break;
		case 0x277: i.op = PpuOpcode::LFDUX; break;
		case 0x288: i.op = PpuOpcode::SUBFE;  break;
		case 0x28a: i.op = PpuOpcode::ADDE;  break;
		case 0x294: i.op = PpuOpcode::STDBRX; break;
		case 0x295: i.op = PpuOpcode::STSWX; break;
		case 0x296: i.op = PpuOpcode::STWBRX; break;
		case 0x297: i.op = PpuOpcode::STFSX; break;
		case 0x2c8: i.op = PpuOpcode::SUBFZE;  break;
		case 0x2ca: i.op = PpuOpcode::ADDZE;  break;
		case 0x2b7: i.op = PpuOpcode::STFSUX; break;
		case 0x2d5: i.op = PpuOpcode::STSWI; break;
		case 0x2d7: i.op = PpuOpcode::STFDX; break;
		case 0x2e8: i.op = PpuOpcode::SUBFME;  break;
		case 0x2e9: i.op = PpuOpcode::MULLD;  break;
		case 0x2ea: i.op = PpuOpcode::ADDME;  break;
		case 0x2eb: i.op = PpuOpcode::MULLW;  break;
		case 0x2f7: i.op = PpuOpcode::STFDUX; break;
		case 0x30a: i.op = PpuOpcode::ADD; break;
		case 0x3c9: i.op = PpuOpcode::DIVDU; break; // OE forms (0x200 in XO set); OE from top-level bit
		case 0x3cb: i.op = PpuOpcode::DIVWU; break;
		case 0x3e9: i.op = PpuOpcode::DIVD; break;
		case 0x3eb: i.op = PpuOpcode::DIVW; break;
		case 0x316: i.op = PpuOpcode::LHBRX; break;
		case 0x318: i.op = PpuOpcode::SRAW; break;
		case 0x31a: i.op = PpuOpcode::SRAD; break;
		case 0x338:
			i.op = PpuOpcode::SRAWI;
			i.sh32 = rb;
			break;
		case 0x33a:
		case 0x33b:
			i.op = PpuOpcode::SRADI;
			i.sh64 = ((w >> 1) & 1) << 5 | rb;
			break;
		case 0x356: i.op = PpuOpcode::EIEIO; break;
		case 0x396: i.op = PpuOpcode::STHBRX; break;
		case 0x39a: i.op = PpuOpcode::EXTSH; break;
		case 0x3ba: i.op = PpuOpcode::EXTSB; break;
		case 0x3d6: i.op = PpuOpcode::ICBI; break;
		case 0x3d7: i.op = PpuOpcode::STFIWX; break;
		case 0x3da: i.op = PpuOpcode::EXTSW; break;
		case 0x3f6: i.op = PpuOpcode::DCBZ; break;
		default: i.op = PpuOpcode::UNK; break;
		}
		break;

	case 0x13: // XL-form (primary 19)
		i.xo = (w >> 1) & 0x3ff;
		i.crfd = (w >> 23) & 7;
		i.crfs = (w >> 18) & 7;
		i.bo = (w >> 21) & 0x1f;  // bits 6..10 (MSB)
		i.bi = (w >> 16) & 0x1f;  // bits 11..15 (MSB)
		i.bh = (w >> 11) & 0x3;   // bits 19..20 (MSB)
		i.crbd = (w >> 21) & 0x1f; // CR logical dest (CRAND/CRNOR/etc.)
		i.crba = (w >> 16) & 0x1f;
		i.crbb = (w >> 11) & 0x1f;
		i.rc0 = (w >> 0) & 1;
		switch (i.xo)
		{
		case 0x000: i.op = PpuOpcode::MCRF; break;
		case 0x010: i.op = PpuOpcode::BCLR; break;
		case 0x021: i.op = PpuOpcode::CRNOR; break;
		case 0x081: i.op = PpuOpcode::CRANDC; break;
		case 0x096: i.op = PpuOpcode::ISYNC; break;
		case 0x0c1: i.op = PpuOpcode::CRXOR; break;
		case 0x0e1: i.op = PpuOpcode::CRNAND; break;
		case 0x101: i.op = PpuOpcode::CRAND; break;
		case 0x121: i.op = PpuOpcode::CREQV; break;
		case 0x1a1: i.op = PpuOpcode::CRORC; break;
		case 0x1c1: i.op = PpuOpcode::CROR; break;
		case 0x210: i.op = PpuOpcode::BCCTR; break;
		default: i.op = PpuOpcode::UNK; break;
		}
		break;

	case 0x20: i.op = PpuOpcode::LWZ; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x21: i.op = PpuOpcode::LWZU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x22: i.op = PpuOpcode::LBZ; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x23: i.op = PpuOpcode::LBZU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x24: i.op = PpuOpcode::STW; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x25: i.op = PpuOpcode::STWU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x26: i.op = PpuOpcode::STB; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x27: i.op = PpuOpcode::STBU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x28: i.op = PpuOpcode::LHZ; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x29: i.op = PpuOpcode::LHZU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x2a: i.op = PpuOpcode::LHA; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x2b: i.op = PpuOpcode::LHAU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x2c: i.op = PpuOpcode::STH; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x2d: i.op = PpuOpcode::STHU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x2e: i.op = PpuOpcode::LMW; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x2f: i.op = PpuOpcode::STMW; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x30: i.op = PpuOpcode::LFS; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x31: i.op = PpuOpcode::LFSU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x32: i.op = PpuOpcode::LFD; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x33: i.op = PpuOpcode::LFDU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x34: i.op = PpuOpcode::STFS; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x35: i.op = PpuOpcode::STFSU; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x36: i.op = PpuOpcode::STFD; i.simm16 = sext64(s64(w & 0xffff), 16); break;
	case 0x37: i.op = PpuOpcode::STFDU; i.simm16 = sext64(s64(w & 0xffff), 16); break;

	case 0x3a: // DS-form loads
		i.ds = sext64(s64((w >> 2) & 0x3fff), 14) << 2;
		switch (w & 3)
		{
		case 0: i.op = PpuOpcode::LD; break;
		case 1: i.op = PpuOpcode::LDU; break;
		case 2: i.op = PpuOpcode::LWA; break;
		default: i.op = PpuOpcode::UNK; break;
		}
		break;

	case 0x3e: // DS-form stores
		i.ds = sext64(s64((w >> 2) & 0x3fff), 14) << 2;
		switch (w & 3)
		{
		case 0: i.op = PpuOpcode::STD; break;
		case 1: i.op = PpuOpcode::STDU; break;
		default: i.op = PpuOpcode::UNK; break;
		}
		break;

	case 0x3b: // FP single (59)
		i.xo = (w >> 1) & 0x1f;
		i.rc0 = (w >> 0) & 1;
		switch (i.xo)
		{
		case 0x12: i.op = PpuOpcode::FDIVS; break;
		case 0x14: i.op = PpuOpcode::FSUBS; break;
		case 0x15: i.op = PpuOpcode::FADDS; break;
		case 0x16: i.op = PpuOpcode::FSQRTS; break;
		case 0x18: i.op = PpuOpcode::FRES; break;
		case 0x19: i.op = PpuOpcode::FMULS; break;
		case 0x1c: i.op = PpuOpcode::FMSUBS; break;
		case 0x1d: i.op = PpuOpcode::FMADDS; break;
		case 0x1e: i.op = PpuOpcode::FNMSUBS; break;
		case 0x1f: i.op = PpuOpcode::FNMADDS; break;
		default: i.op = PpuOpcode::UNK; break;
		}
		break;

	case 0x3f: // FP double (63)
		i.xo = (w >> 1) & 0x3ff;
		i.rc0 = (w >> 0) & 1;
		// CR-field destination (FCMPU/FCMPO/MCRFS/MTCFSFI) and source (MCRFS):
		// BF at bits 6..10 (LSB 23..25), BFA at bits 11..13 (LSB 18..20).
		i.crfd = (w >> 23) & 7;
		i.crfs = (w >> 18) & 7;
		{
			// A/B-form first (5-bit XO), magnet X-form for the rest.
			const u32 xo5 = (w >> 1) & 0x1f;
			switch (xo5)
			{
			case 0x12: i.op = PpuOpcode::FDIV; break;
			case 0x14: i.op = PpuOpcode::FSUB; break;
			case 0x15: i.op = PpuOpcode::FADD; break;
			case 0x16: i.op = PpuOpcode::FSQRT; break;
			case 0x17: i.op = PpuOpcode::FSEL; break;
			case 0x19: i.op = PpuOpcode::FMUL; break;
			case 0x1a: i.op = PpuOpcode::FRSQRTE; break;
			case 0x1c: i.op = PpuOpcode::FMSUB; break;
			case 0x1d: i.op = PpuOpcode::FMADD; break;
			case 0x1e: i.op = PpuOpcode::FNMSUB; break;
			case 0x1f: i.op = PpuOpcode::FNMADD; break;
			default:
				switch (i.xo)
				{
				case 0x000: i.op = PpuOpcode::FCMPU; break;
				case 0x00c: i.op = PpuOpcode::FRSP; break;
				case 0x00e: i.op = PpuOpcode::FCTIW; break;
				case 0x00f: i.op = PpuOpcode::FCTIWZ; break;
				case 0x020: i.op = PpuOpcode::FCMPO; break;
				case 0x026: i.op = PpuOpcode::MTFSB1; i.crbd = (w >> 21) & 0x1f; break;
				case 0x028: i.op = PpuOpcode::FNEG; break;
				case 0x040: i.op = PpuOpcode::MCRFS; break;
				case 0x046: i.op = PpuOpcode::MTFSB0; i.crbd = (w >> 21) & 0x1f; break;
				case 0x048: i.op = PpuOpcode::FMR; break;
				case 0x086: i.op = PpuOpcode::MTFSFI; i.crfd = (w >> 23) & 7; i.iu = (w >> 12) & 0xf; break;
				case 0x088: i.op = PpuOpcode::FNABS; break;
				case 0x108: i.op = PpuOpcode::FABS; break;
				case 0x247: i.op = PpuOpcode::MFFS; i.rc0 = (w & 1); break;
				case 0x2c7: i.op = PpuOpcode::MTFSF; i.rc0 = (w & 1); break;
				case 0x32e: i.op = PpuOpcode::FCTID; break;
				case 0x32f: i.op = PpuOpcode::FCTIDZ; break;
				case 0x34e: i.op = PpuOpcode::FCFID; break;
				default: i.op = PpuOpcode::UNK; break;
				}
				break;
			}
		}
		break;

	default:
		i.op = PpuOpcode::UNK;
		break;
	}

	return i;
}

} // namespace cellforge::ppu