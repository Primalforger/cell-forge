#pragma once

#include "ppu_types.h"

// PPU instruction decoder.
//
// The primary opcode is bits 26..31; the X-form (31) and XL-form (19) are
// further split on the 10-bit XO field (bits 1..10); MD-form (30) on the
// 4-bit selector (bits 1..4); DS-form (58/62) on bits 0..1; FP A/B-forms
// (59/63) on the 5-bit XO (bits 1..5) / 10-bit XO.
//
// Field positions below are drawn from RPCS3's `ppu_opcode_t` union (MSB
// indexing: bit 0 = most significant bit of the 32-bit instruction).

namespace cellforge::ppu {

enum class PpuOpcode : u16
{
	UNK = 0,

	// D-form immediate arithmetic (primary 2..15)
	MULLI,      // 7
	SUBFIC,     // 8
	CMPLI,      // 10
	CMPI,       // 11
	ADDIC,      // 12 (record form via bit 26)
	ADDI,       // 14
	ADDIS,      // 15
	ORI, ORIS, XORI, XORIS, ANDI, ANDIS, // D-form logical (24..29)

	// B-form (primary 18) and BC (16)
	B,
	BC,

	// M-form rotate (primary 20/21/23)
	RLWIMI,
	RLWINM,
	RLWNM,

	// MD-form rotate64 (primary 30)
	RLDICL,
	RLDICR,
	RLDIC,
	RLDIMI,
	RLDCL,
	RLDCR,

	// X-form (primary 31)
	// fixed-point add/sub
	ADD, ADDC, ADDE, ADDME, ADDZE, SUBF, SUBFC, SUBFE, SUBFME, SUBFZE, NEG,
	// logical
	AND, ANDC, NAND, OR, ORC, NOR, XOR, EQV,
	// compare / count
	CMP, CMPL, CNTLZW, CNTLZD,
	// shifts
	SLW, SLD, SRW, SRD, SRAW, SRAWI, SRAD, SRADI,
	EXTSB, EXTSH, EXTSW,
	// multiply / divide
	MULHW, MULHWU, MULHD, MULHDU, MULLW, MULLD,
	DIVW, DIVWU, DIVD, DIVDU,
	// trap
	TW, TD, TWI, TDI,
	// special registers
	MFSPR, MTSPR, MFTB,
	MFCR, MFOCRF, MTOCRF, MTCRF,
	// memory / cache / sync
	LBZX, LBZUX, LHZX, LHZUX, LHAX, LHAUX, LWZX, LWZUX, LDX, LDUX,
	LWAX, LWAUX, LWARX, LDARX,
	STBX, STBUX, STHX, STHUX, STWX, STWUX, STDX, STDUX, STWCX, STDCX,
	LFSX, LFSUX, LFDX, LFDUX, STFSX, STFSUX, STFDX, STFDUX, STFIWX,
	LWBRX, LHBRX, LDBRX, STWBRX, STHBRX, STDBRX,
	LSWX, LSWI, STSWX, STSWI,
	DCBZ, DCBI, DCBF, DCBST, DCBT, DCBTST, ICBI,
	EIEIO, SYNC, SYNC_L, ISYNC,
	MFVSCR, MTVSCR, // reserved (out of scope)
	NOP,            // ori r0,r0,0 is decoded as ADDI/ORI; NOP unused placeholder

	// XL-form branch (primary 19)
	MCRF,
	BCLR, BCCTR,
	CRAND, CRANDC, CREQV, CRNAND, CRNOR, CROR, CRORC, CRXOR,

	// D-form loads/stores (primary 32..47)
	LWZ, LWZU, LBZ, LBZU, STW, STWU, STB, STBU, LHZ, LHZU, LHA, LHAU, STH, STHU,
	LMW, STMW,

	// D-form FP loads/stores (primary 48..55)
	LFS, LFSU, LFD, LFDU, STFS, STFSU, STFD, STFDU,

	// DS-form (primary 58/62)
	LD, LDU, LWA, STD, STDU,

	// FP A/B-form (primary 59/63)
	FADD, FADDS, FSUB, FSUBS, FMUL, FMULS, FDIV, FDIVS, FSQRT, FSQRTS,
	FMADD, FMADDS, FMSUB, FMSUBS, FNMSUB, FNMSUBS, FNMADD, FNMADDS,
	FSEL, FRES, FRSQRTE, FRSP,
	FMR, FNEG, FABS, FNABS,
	FCMPU, FCMPO, FCTIW, FCTIWZ, FCTID, FCTIDZ, FCFID,
	MFFS, MTFSB0, MTFSB1, MTFSF, MTFSFI, MCRFS,

	// Vector
	VXOR, VOR, VADDUBM, VSUBUBM, VSUBUBS, VSUBSBS, VSUM4SHS, VSPLTISW, VCFSX, VSLDOI, VSLB, VSLO, VSLW, VSPLTW, VADDFP, VMADDFP,
	VRSQRTEFP, VREFP, VSUBFP, VNMSUBFP, VPERM, VANDC, VSEL, VCMPEQFP, VCMPGTFP,
	VPKSHSS, VMRGHB, VMULEUB, VMRGHW,
	VMRGLW, LVX, STVX, LVLX, LVRX, STVLX, STVRX, STVEWX,

	// System (primary 17)
	SC,
};

// Pre-decoded instruction. Field meanings follow RPCS3 `ppu_opcode_t`.
struct PpuInstruction
{
	PpuOpcode op = PpuOpcode::UNK;
	u32 raw = 0;

	// GPR indices (X/M/DS/XO-form: bits 6..20)
	u32 rd = 0, rs = 0, rt = 0, ra = 0, rb = 0;

	// FPR indices
	u32 frd = 0, frs = 0, fra = 0, frb = 0, frc = 0;

	// Condition / compare
	u32 crfd = 0, crfs = 0;
	u32 crbd = 0, crba = 0, crbb = 0;
	u32 bo = 0, bi = 0;
	u32 bh = 0;

	// SPR / CRF mask
	u32 spr = 0;  // raw 10-bit field value (bits 11..20 MSB); reverse to get SPR number
	u32 crm = 0;  // CR field mask (bits 12..19 MSB, fxm)
	u32 flm = 0;  // FPSCR field mask (MTFSF)
	u32 lev = 0;  // SC lev code (bits 20..26 MSB → LSB 5..11)

	// Immediate values (pre sign-extended / shifted where noted)
	s64 simm16 = 0;  // D-form 16-bit signed
	u64 uimm16 = 0;  // D-form 16-bit unsigned (logical)
	s64 li = 0;      // B-form target offset (signed 24-bit << 2)
	s64 bd = 0;      // BC-form target offset (signed 14-bit << 2)
	s64 ds = 0;      // DS-form target offset (signed 14-bit << 2, low 2 zero)

	// Rotate & mask
	u32 sh32 = 0, sh64 = 0;
	u32 mb32 = 0, me32 = 0;
	u32 mbe = 0; // 64-bit mask end
	u32 mdxo = 0; // MD-form selector (bits 1..4)

	u32 xo = 0;   // X-form / XL-form 10-bit XO
	u32 iu = 0;   // MTFSFI IMM (bits 16..19)

	bool lk = false;
	bool aa = false;
	bool rc0 = false; // X-form record bit (bit 31)
	bool oe = false;  // X-form overflow enable (bit 21 == XO bit 0x200)
	bool l10 = false; // bit 10 (CMP length / DS selector)
	bool l11 = false; // bit 11 (MTOCRF wide-crm selector)
	bool l16 = false; // bit 16 (X-form: selects 8/9-bit ops, currently pragma)
};

// Decode one 32-bit big-endian instruction word.
PpuInstruction ppu_decode(u32 w);

} // namespace cellforge::ppu