#pragma once

#include "spu_types.h"

#include <array>
#include <cstring>

// SPU decoder. The 2048-entry fast lookup table and bitfield layout replicate
// RPCS3's `spu_decoder`/`spu_opcode_t` exactly (see
// resources/rpcs3/rpcs3/Emu/Cell/SPUOpcodes.h): `decode(inst) = table[inst >> 21]`.

namespace cellforge::spu {

enum class SpuOpcode : u16
{
	UNK,

	STOP, LNOP, SYNC, DSYNC, SYSCALL, MFSPR, RDCH, RCHCNT,
	SF, OR, BG, SFH, NOR, ABSDB,
	ROT, ROTM, ROTMA, SHL, ROTH, ROTHM, ROTMAH, SHLH,
	ROTI, ROTMI, ROTMAI, SHLI, ROTHI, ROTHMI, ROTMAHI, SHLHI,
	A, AND, CG, AH, NAND, AVGB,
	MTSPR, WRCH,
	BIZ, BINZ, BIHZ, BIHNZ,
	STOPD, STQX,
	BI, BISL, IRET, BISLED, HBR,
	GB, GBH, GBB, FSM, FSMH, FSMB,
	FREST, FRSQEST,
	LQX, ROTQBYBI, ROTQMBYBI, SHLQBYBI,
	CBX, CHX, CWX, CDX,
	ROTQBI, ROTQMBI, SHLQBI,
	ROTQBY, ROTQMBY, SHLQBY,
	ORX, CBD, CHD, CWD, CDD,
	ROTQBII, ROTQMBII, SHLQBII,
	ROTQBYI, ROTQMBYI, SHLQBYI,
	NOP,
	CGT, XOR, CGTH, EQV, CGTB, SUMB,
	HGT, CLZ, XSWD, XSHW, CNTB, XSBH,
	CLGT, ANDC, FCGT, DFCGT, FA, FS, FM,
	CLGTH, ORC, FCMGT, DFCMGT, DFA, DFS, DFM,
	CLGTB, HLGT,
	DFMA, DFMS, DFNMS, DFNMA,
	CEQ, MPYHHU, ADDX, SFX, CGX, BGX,
	MPYHHA, MPYHHAU,
	FSCRRD, FESD, FRDS, FSCRWR, DFTSV,
	FCEQ, DFCEQ, MPY, MPYH, MPYHH, MPYS,
	CEQH, FCMEQ, DFCMEQ, MPYU, CEQB, FI, HEQ,
	CFLTS, CFLTU, CSFLT, CUFLT,
	BRZ, STQA, BRNZ, BRHZ, BRHNZ, STQR,
	BRA, LQA, BRASL, BR, FSMBI, BRSL, LQR,
	IL, ILHU, ILH, IOHL,
	ORI, ORHI, ORBI, SFI, SFHI, ANDI, ANDHI, ANDBI,
	AI, AHI, STQD, LQD,
	XORI, XORHI, XORBI, CGTI, CGTHI, CGTBI, HGTI,
	CLGTI, CLGTHI, CLGTBI, HLGTI,
	MPYI, MPYUI, CEQI, CEQHI, CEQBI, HEQI,
	HBRA, HBRR, ILA,
	SELB, SHUFB, MPYA, FNMS, FMA, FMS,
};

// Decode-time bitfields (bit positions match the SPU ISA / RPCS3 spu_opcode_t).
struct SpuInstruction
{
	SpuOpcode op = SpuOpcode::UNK;
	u32 raw = 0;

	u32 rt = 0;   // bits 25..31
	u32 ra = 0;   // bits 18..24
	u32 rb = 0;   // bits 11..17
	u32 rt4 = 0;  // bits 4..10 (4-operand form target)

	u32 i7u = 0;  // bits 11..17
	s32 si7 = 0;  // same, signed
	u32 i8u = 0;  // bits 10..17
	u32 i10u = 0; // bits 8..17
	s32 si10 = 0; // same, signed
	u32 i16u = 0; // bits 9..24
	s32 si16 = 0; // same, signed
	u32 i18u = 0; // bits 7..24

	bool e = false; // bit 13 (MSB-numbered), enable interrupts
	bool d = false; // bit 12 (MSB-numbered), disable interrupts
	bool c = false; // bit 11 (MSB-numbered), SYNC ordering bit
};

namespace detail {

struct SpuRawOpcode
{
	u32 magn;
	u32 value;
	SpuOpcode op;
};

// Same entries, values and magns as RPCS3's SPUOpcodes.h instruction table.
constexpr std::array<SpuRawOpcode, 200> kSpuRawOpcodes = {{
	// clang-format off
	{ 0, 0x000, SpuOpcode::STOP },     { 0, 0x001, SpuOpcode::LNOP },
	{ 0, 0x002, SpuOpcode::SYNC },     { 0, 0x003, SpuOpcode::DSYNC },
	{ 0, 0x008, SpuOpcode::SYSCALL },  { 0, 0x00c, SpuOpcode::MFSPR },
	{ 0, 0x00d, SpuOpcode::RDCH },
	{ 0, 0x00f, SpuOpcode::RCHCNT },   { 0, 0x040, SpuOpcode::SF },
	{ 0, 0x041, SpuOpcode::OR },       { 0, 0x042, SpuOpcode::BG },
	{ 0, 0x048, SpuOpcode::SFH },      { 0, 0x049, SpuOpcode::NOR },
	{ 0, 0x053, SpuOpcode::ABSDB },    { 0, 0x058, SpuOpcode::ROT },
	{ 0, 0x059, SpuOpcode::ROTM },     { 0, 0x05a, SpuOpcode::ROTMA },
	{ 0, 0x05b, SpuOpcode::SHL },      { 0, 0x05c, SpuOpcode::ROTH },
	{ 0, 0x05d, SpuOpcode::ROTHM },    { 0, 0x05e, SpuOpcode::ROTMAH },
	{ 0, 0x05f, SpuOpcode::SHLH },     { 0, 0x078, SpuOpcode::ROTI },
	{ 0, 0x079, SpuOpcode::ROTMI },    { 0, 0x07a, SpuOpcode::ROTMAI },
	{ 0, 0x07b, SpuOpcode::SHLI },     { 0, 0x07c, SpuOpcode::ROTHI },
	{ 0, 0x07d, SpuOpcode::ROTHMI },   { 0, 0x07e, SpuOpcode::ROTMAHI },
	{ 0, 0x07f, SpuOpcode::SHLHI },    { 0, 0x0c0, SpuOpcode::A },
	{ 0, 0x0c1, SpuOpcode::AND },      { 0, 0x0c2, SpuOpcode::CG },
	{ 0, 0x0c8, SpuOpcode::AH },       { 0, 0x0c9, SpuOpcode::NAND },
	{ 0, 0x0d3, SpuOpcode::AVGB },     { 0, 0x10c, SpuOpcode::MTSPR },
	{ 0, 0x10d, SpuOpcode::WRCH },     { 0, 0x128, SpuOpcode::BIZ },
	{ 0, 0x129, SpuOpcode::BINZ },     { 0, 0x12a, SpuOpcode::BIHZ },
	{ 0, 0x12b, SpuOpcode::BIHNZ },    { 0, 0x140, SpuOpcode::STOPD },
	{ 0, 0x144, SpuOpcode::STQX },     { 0, 0x1a8, SpuOpcode::BI },
	{ 0, 0x1a9, SpuOpcode::BISL },     { 0, 0x1aa, SpuOpcode::IRET },
	{ 0, 0x1ab, SpuOpcode::BISLED },   { 0, 0x1ac, SpuOpcode::HBR },
	{ 0, 0x1b0, SpuOpcode::GB },       { 0, 0x1b1, SpuOpcode::GBH },
	{ 0, 0x1b2, SpuOpcode::GBB },      { 0, 0x1b4, SpuOpcode::FSM },
	{ 0, 0x1b5, SpuOpcode::FSMH },     { 0, 0x1b6, SpuOpcode::FSMB },
	{ 0, 0x1b8, SpuOpcode::FREST },    { 0, 0x1b9, SpuOpcode::FRSQEST },
	{ 0, 0x1c4, SpuOpcode::LQX },      { 0, 0x1cc, SpuOpcode::ROTQBYBI },
	{ 0, 0x1cd, SpuOpcode::ROTQMBYBI },{ 0, 0x1cf, SpuOpcode::SHLQBYBI },
	{ 0, 0x1d4, SpuOpcode::CBX },      { 0, 0x1d5, SpuOpcode::CHX },
	{ 0, 0x1d6, SpuOpcode::CWX },      { 0, 0x1d7, SpuOpcode::CDX },
	{ 0, 0x1d8, SpuOpcode::ROTQBI },   { 0, 0x1d9, SpuOpcode::ROTQMBI },
	{ 0, 0x1db, SpuOpcode::SHLQBI },   { 0, 0x1dc, SpuOpcode::ROTQBY },
	{ 0, 0x1dd, SpuOpcode::ROTQMBY },  { 0, 0x1df, SpuOpcode::SHLQBY },
	{ 0, 0x1f0, SpuOpcode::ORX },      { 0, 0x1f4, SpuOpcode::CBD },
	{ 0, 0x1f5, SpuOpcode::CHD },      { 0, 0x1f6, SpuOpcode::CWD },
	{ 0, 0x1f7, SpuOpcode::CDD },      { 0, 0x1f8, SpuOpcode::ROTQBII },
	{ 0, 0x1f9, SpuOpcode::ROTQMBII }, { 0, 0x1fb, SpuOpcode::SHLQBII },
	{ 0, 0x1fc, SpuOpcode::ROTQBYI },  { 0, 0x1fd, SpuOpcode::ROTQMBYI },
	{ 0, 0x1ff, SpuOpcode::SHLQBYI },  { 0, 0x201, SpuOpcode::NOP },
	{ 0, 0x240, SpuOpcode::CGT },      { 0, 0x241, SpuOpcode::XOR },
	{ 0, 0x248, SpuOpcode::CGTH },     { 0, 0x249, SpuOpcode::EQV },
	{ 0, 0x250, SpuOpcode::CGTB },     { 0, 0x253, SpuOpcode::SUMB },
	{ 0, 0x258, SpuOpcode::HGT },      { 0, 0x2a5, SpuOpcode::CLZ },
	{ 0, 0x2a6, SpuOpcode::XSWD },     { 0, 0x2ae, SpuOpcode::XSHW },
	{ 0, 0x2b4, SpuOpcode::CNTB },     { 0, 0x2b6, SpuOpcode::XSBH },
	{ 0, 0x2c0, SpuOpcode::CLGT },     { 0, 0x2c1, SpuOpcode::ANDC },
	{ 0, 0x2c2, SpuOpcode::FCGT },     { 0, 0x2c3, SpuOpcode::DFCGT },
	{ 0, 0x2c4, SpuOpcode::FA },       { 0, 0x2c5, SpuOpcode::FS },
	{ 0, 0x2c6, SpuOpcode::FM },       { 0, 0x2c8, SpuOpcode::CLGTH },
	{ 0, 0x2c9, SpuOpcode::ORC },      { 0, 0x2ca, SpuOpcode::FCMGT },
	{ 0, 0x2cb, SpuOpcode::DFCMGT },   { 0, 0x2cc, SpuOpcode::DFA },
	{ 0, 0x2cd, SpuOpcode::DFS },      { 0, 0x2ce, SpuOpcode::DFM },
	{ 0, 0x2d0, SpuOpcode::CLGTB },    { 0, 0x2d8, SpuOpcode::HLGT },
	{ 0, 0x35c, SpuOpcode::DFMA },     { 0, 0x35d, SpuOpcode::DFMS },
	{ 0, 0x35e, SpuOpcode::DFNMS },    { 0, 0x35f, SpuOpcode::DFNMA },
	{ 0, 0x3c0, SpuOpcode::CEQ },      { 0, 0x3ce, SpuOpcode::MPYHHU },
	{ 0, 0x340, SpuOpcode::ADDX },     { 0, 0x341, SpuOpcode::SFX },
	{ 0, 0x342, SpuOpcode::CGX },      { 0, 0x343, SpuOpcode::BGX },
	{ 0, 0x346, SpuOpcode::MPYHHA },   { 0, 0x34e, SpuOpcode::MPYHHAU },
	{ 0, 0x398, SpuOpcode::FSCRRD },   { 0, 0x3b8, SpuOpcode::FESD },
	{ 0, 0x3b9, SpuOpcode::FRDS },     { 0, 0x3ba, SpuOpcode::FSCRWR },
	{ 0, 0x3bf, SpuOpcode::DFTSV },    { 0, 0x3c2, SpuOpcode::FCEQ },
	{ 0, 0x3c3, SpuOpcode::DFCEQ },    { 0, 0x3c4, SpuOpcode::MPY },
	{ 0, 0x3c5, SpuOpcode::MPYH },     { 0, 0x3c6, SpuOpcode::MPYHH },
	{ 0, 0x3c7, SpuOpcode::MPYS },     { 0, 0x3c8, SpuOpcode::CEQH },
	{ 0, 0x3ca, SpuOpcode::FCMEQ },    { 0, 0x3cb, SpuOpcode::DFCMEQ },
	{ 0, 0x3cc, SpuOpcode::MPYU },     { 0, 0x3d0, SpuOpcode::CEQB },
	{ 0, 0x3d4, SpuOpcode::FI },       { 0, 0x3d8, SpuOpcode::HEQ },
	{ 1, 0x1d8, SpuOpcode::CFLTS },    { 1, 0x1d9, SpuOpcode::CFLTU },
	{ 1, 0x1da, SpuOpcode::CSFLT },    { 1, 0x1db, SpuOpcode::CUFLT },
	{ 2, 0x040, SpuOpcode::BRZ },      { 2, 0x041, SpuOpcode::STQA },
	{ 2, 0x042, SpuOpcode::BRNZ },     { 2, 0x044, SpuOpcode::BRHZ },
	{ 2, 0x046, SpuOpcode::BRHNZ },    { 2, 0x047, SpuOpcode::STQR },
	{ 2, 0x060, SpuOpcode::BRA },      { 2, 0x061, SpuOpcode::LQA },
	{ 2, 0x062, SpuOpcode::BRASL },    { 2, 0x064, SpuOpcode::BR },
	{ 2, 0x065, SpuOpcode::FSMBI },    { 2, 0x066, SpuOpcode::BRSL },
	{ 2, 0x067, SpuOpcode::LQR },      { 2, 0x081, SpuOpcode::IL },
	{ 2, 0x082, SpuOpcode::ILHU },     { 2, 0x083, SpuOpcode::ILH },
	{ 2, 0x0c1, SpuOpcode::IOHL },     { 3, 0x004, SpuOpcode::ORI },
	{ 3, 0x005, SpuOpcode::ORHI },     { 3, 0x006, SpuOpcode::ORBI },
	{ 3, 0x00c, SpuOpcode::SFI },      { 3, 0x00d, SpuOpcode::SFHI },
	{ 3, 0x014, SpuOpcode::ANDI },     { 3, 0x015, SpuOpcode::ANDHI },
	{ 3, 0x016, SpuOpcode::ANDBI },    { 3, 0x01c, SpuOpcode::AI },
	{ 3, 0x01d, SpuOpcode::AHI },      { 3, 0x024, SpuOpcode::STQD },
	{ 3, 0x034, SpuOpcode::LQD },      { 3, 0x044, SpuOpcode::XORI },
	{ 3, 0x045, SpuOpcode::XORHI },    { 3, 0x046, SpuOpcode::XORBI },
	{ 3, 0x04c, SpuOpcode::CGTI },     { 3, 0x04d, SpuOpcode::CGTHI },
	{ 3, 0x04e, SpuOpcode::CGTBI },    { 3, 0x04f, SpuOpcode::HGTI },
	{ 3, 0x05c, SpuOpcode::CLGTI },    { 3, 0x05d, SpuOpcode::CLGTHI },
	{ 3, 0x05e, SpuOpcode::CLGTBI },   { 3, 0x05f, SpuOpcode::HLGTI },
	{ 3, 0x074, SpuOpcode::MPYI },     { 3, 0x075, SpuOpcode::MPYUI },
	{ 3, 0x07c, SpuOpcode::CEQI },     { 3, 0x07d, SpuOpcode::CEQHI },
	{ 3, 0x07e, SpuOpcode::CEQBI },    { 3, 0x07f, SpuOpcode::HEQI },
	{ 4, 0x008, SpuOpcode::HBRA },     { 4, 0x009, SpuOpcode::HBRR },
	{ 4, 0x021, SpuOpcode::ILA },      { 7, 0x008, SpuOpcode::SELB },
	{ 7, 0x00b, SpuOpcode::SHUFB },    { 7, 0x00c, SpuOpcode::MPYA },
	{ 7, 0x00d, SpuOpcode::FNMS },     { 7, 0x00e, SpuOpcode::FMA },
	{ 7, 0x00f, SpuOpcode::FMS },
	// clang-format on
}};

consteval std::array<SpuOpcode, 2048> build_decode_table()
{
	std::array<SpuOpcode, 2048> table{};
	table.fill(SpuOpcode::UNK);
	for (const SpuRawOpcode& entry : kSpuRawOpcodes)
	{
		for (u32 i = 0; i < (1u << entry.magn); i++)
		{
			table[(entry.value << entry.magn) | i] = entry.op;
		}
	}
	return table;
}

} // namespace detail

constexpr std::array<SpuOpcode, 2048> spu_decode_table = detail::build_decode_table();

inline constexpr SpuOpcode spu_decode_opcode(u32 inst)
{
	return spu_decode_table[inst >> 21];
}

inline constexpr SpuInstruction spu_decode(u32 inst)
{
	SpuInstruction op;
	op.raw = inst;
	op.op = spu_decode_opcode(inst);
	op.rt = inst & 0x7f;
	op.ra = (inst >> 7) & 0x7f;
	op.rb = (inst >> 14) & 0x7f;
	op.rt4 = (inst >> 21) & 0x7f;
	op.i7u = (inst >> 14) & 0x7f;
	op.si7 = sext(static_cast<s32>(op.i7u), 7);
	op.i8u = (inst >> 14) & 0xff;
	op.i10u = (inst >> 14) & 0x3ff;
	op.si10 = sext(static_cast<s32>(op.i10u), 10);
	op.i16u = (inst >> 7) & 0xffff;
	op.si16 = static_cast<s16>(op.i16u);
	op.i18u = (inst >> 7) & 0x3ffff;
	op.e = (inst & (1u << 18)) != 0;
	op.d = (inst & (1u << 19)) != 0;
	op.c = (inst & (1u << 20)) != 0;
	return op;
}

} // namespace cellforge::spu