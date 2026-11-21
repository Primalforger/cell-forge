#include <cstdint>

#include <gtest/gtest.h>

#include "../../src/spu/decoder.h"
#include "../../src/spu/local_store.h"
#include "../../src/spu/spu_types.h"

using namespace cellforge::spu;

namespace {

// The 11-bit opcode field for a given named opcode, as `value << magn` in the
// SPU ISA (matches the RPCS3-derived constant table). The table itself is
// treated as the specification here; these helpers exist so tests can express
// instructions the way the hardware encodes them.
u32 opcode_field(SpuOpcode op)
{
	for (const detail::SpuRawOpcode& e : detail::kSpuRawOpcodes)
	{
		if (e.op == op)
		{
			return (e.value << e.magn);
		}
	}
	return 0x7ff;
}

// 3-operand register form: bits 25-31 = rt, 18-24 = ra, 11-17 = rb.
u32 enc3(SpuOpcode op, u32 rt, u32 ra, u32 rb)
{
	return (opcode_field(op) << 21) | (rb << 14) | (ra << 7) | rt;
}

// 4-operand form: the 11-bit decode index (inst >> 21) is `opcode << 7 | rt4`,
// so the destination register (rt4, LSB 21..27) aliases the low 7 bits of the
// opcode field. ra/rb follow, and rc sits in the rt position (LSB 0..6).
u32 enc4(SpuOpcode op, u32 rt4, u32 ra, u32 rb, u32 rc)
{
	return (opcode_field(op) << 21) | (rt4 << 21) | (rb << 14) | (ra << 7) | rc;
}

u32 enc_i7(SpuOpcode op, u32 rt, u32 ra, u32 i7)
{
	return (opcode_field(op) << 21) | ((i7 & 0x7f) << 14) | (ra << 7) | rt;
}

} // namespace

TEST(SpuDecoder, CanonicalOpcodeWords)
{
	// Hand-packed, toolchain-independent ground truth for the opcodes whose
	// 11-bit field is a value we trust directly from the ISA.
	EXPECT_EQ(spu_decode(0x00000000).op, SpuOpcode::STOP);
	EXPECT_EQ(spu_decode(0x001u << 21).op, SpuOpcode::LNOP);
	EXPECT_EQ(spu_decode(0x002u << 21).op, SpuOpcode::SYNC);
	EXPECT_EQ(spu_decode(0x003u << 21).op, SpuOpcode::DSYNC);
	EXPECT_EQ(spu_decode(0x40200000).op, SpuOpcode::NOP);
}

TEST(SpuDecoder, StopSignalField)
{
	// STOP's signal code lives in bits 13..0.
	const SpuInstruction inst = spu_decode(0x00002111);
	EXPECT_EQ(inst.op, SpuOpcode::STOP);
	EXPECT_EQ(inst.raw, 0x00002111u);
}

TEST(SpuDecoder, RegisterFieldsAndOpcode)
{
	const SpuInstruction a = spu_decode(enc3(SpuOpcode::A, 0, 1, 2));
	EXPECT_EQ(a.op, SpuOpcode::A);
	EXPECT_EQ(a.rt, 0u);
	EXPECT_EQ(a.ra, 1u);
	EXPECT_EQ(a.rb, 2u);

	// FMA is 4-operand: dest in rt4, "c" operand in the rt field.
	const SpuInstruction fma = spu_decode(enc4(SpuOpcode::FMA, 17, 18, 19, 20));
	EXPECT_EQ(fma.op, SpuOpcode::FMA);
	EXPECT_EQ(fma.rt4, 17u);
	EXPECT_EQ(fma.ra, 18u);
	EXPECT_EQ(fma.rb, 19u);
	EXPECT_EQ(fma.rt, 20u); // == rc
}

TEST(SpuDecoder, SignedImmediateExtraction)
{
	// SFI rt, ra, si10 (magn 3, 10-bit signed immediate).
	const SpuInstruction sfi = spu_decode((opcode_field(SpuOpcode::SFI) << 21) | (0x3ffu << 14) | (7u << 7) | 12u);
	EXPECT_EQ(sfi.op, SpuOpcode::SFI);
	EXPECT_EQ(sfi.i10u, 0x3ffu);
	EXPECT_EQ(sfi.si10, -1);
	EXPECT_EQ(sfi.rt, 12u);
	EXPECT_EQ(sfi.ra, 7u);

	// ILH / IOHL carry a 16-bit immediate in bits 9..24 (LSB 7..22).
	const SpuInstruction ilh = spu_decode((opcode_field(SpuOpcode::ILH) << 21) | (0xabcd << 7) | 3u);
	EXPECT_EQ(ilh.op, SpuOpcode::ILH);
	EXPECT_EQ(ilh.i16u, 0xabcdu);
	EXPECT_EQ(ilh.si16, static_cast<s16>(0xabcd));

	// ILA carries an 18-bit immediate.
	const SpuInstruction ila = spu_decode((opcode_field(SpuOpcode::ILA) << 21) | (0x12345u << 7) | 5u);
	EXPECT_EQ(ila.op, SpuOpcode::ILA);
	EXPECT_EQ(ila.i18u, 0x12345u);
	EXPECT_EQ(ila.rt, 5u);
}

TEST(SpuDecoder, BranchFormImmediate)
{
	// BRZ rt, i16 (magn 2, 16-bit forward offset, rt required by ISA).
	const SpuInstruction brz = spu_decode((opcode_field(SpuOpcode::BRZ) << 21) | (0x1234u << 7) | 8u);
	EXPECT_EQ(brz.op, SpuOpcode::BRZ);
	EXPECT_EQ(brz.i16u, 0x1234u);
	EXPECT_EQ(brz.rt, 8u);
}

TEST(SpuDecoder, Immediate8And7)
{
	// ORBI rt, ra, i8u (bits 10..17).
	const SpuInstruction orbi = spu_decode((opcode_field(SpuOpcode::ORBI) << 21) | (0xa5u << 14) | (2u << 7) | 9u);
	EXPECT_EQ(orbi.op, SpuOpcode::ORBI);
	EXPECT_EQ(orbi.i8u, 0xa5u);

	// SHLI rt, ra, i7 (unsigned 7-bit shift, bits 11..17).
	const SpuInstruction shli = spu_decode(enc_i7(SpuOpcode::SHLI, 4, 3, 5));
	EXPECT_EQ(shli.op, SpuOpcode::SHLI);
	EXPECT_EQ(shli.i7u, 5u);
	EXPECT_EQ(shli.si7, 5);
}

TEST(SpuDecoder, InterruptAndSyncBits)
{
	// e = bit13 (LSB 18), d = bit12 (LSB 19), c = bit11 (LSB 20) of the branch-slot.
	const SpuInstruction bi = spu_decode(enc3(SpuOpcode::BI, 0, 0, 0) | (1u << 18));
	EXPECT_EQ(bi.op, SpuOpcode::BI);
	EXPECT_TRUE(bi.e);
	EXPECT_FALSE(bi.d);
	EXPECT_FALSE(bi.c);

	const SpuInstruction ir = spu_decode(enc3(SpuOpcode::IRET, 0, 0, 0) | (1u << 18) | (1u << 19) | (1u << 20));
	EXPECT_EQ(ir.op, SpuOpcode::IRET);
	EXPECT_TRUE(ir.e);
	EXPECT_TRUE(ir.d);
	EXPECT_TRUE(ir.c);
}

TEST(SpuDecoder, UnknownOpcodesReportUnk)
{
	// Unmapped top-11 fields must fall through to UNK. 0x00e is a hole between
	// RDCH (0x00d) and RCHCNT (0x00f); 0x114 lies between IOHL/IL-family and
	// BIZ. (0x7ff is NOT a hole: FMS {magn 7, value 0x0f} covers 0x780..0x7ff.)
	EXPECT_EQ(spu_decode(0x00e << 21).op, SpuOpcode::UNK);
	EXPECT_EQ(spu_decode(0x114u << 21).op, SpuOpcode::UNK);
}

TEST(SpuDecoder, FullTableCoverage)
{
	// Every named opcode is reachable through its own canonical top field.
	int reachable = 0;
	for (const detail::SpuRawOpcode& e : detail::kSpuRawOpcodes)
	{
		const SpuInstruction inst = spu_decode((e.value << e.magn) << 21);
		EXPECT_EQ(inst.op, e.op);
		reachable++;
	}
	EXPECT_EQ(reachable, detail::kSpuRawOpcodes.size());

	// Instructions with a non-zero magn alias over their full field range.
	for (const detail::SpuRawOpcode& e : detail::kSpuRawOpcodes)
	{
		for (u32 i = 0; i < (1u << e.magn); i++)
		{
			EXPECT_EQ(spu_decode(((e.value << e.magn) | i) << 21).op, e.op);
		}
	}
}

TEST(SpuVReg, BigEndianLaneLayout)
{
	const VReg v = VRegBuilder().w1(0x01020304).w3(0x8899aabb);
	// u32(1) occupies bytes 4..7; byte 0 is the MSB of word 0.
	EXPECT_EQ(v.byte(4), 0x01);
	EXPECT_EQ(v.byte(7), 0x04);
	EXPECT_EQ(v.u32(1), 0x01020304u);
	EXPECT_EQ(v.u32(3), 0x8899aabbu);

	const VReg from = VReg::from32r(0xdeadbeef);
	EXPECT_EQ(from.u32(0), 0xdeadbeefu);
	EXPECT_EQ(from.u32(3), 0xdeadbeefu);

	const VReg halves = VReg::from64(0x0011223344556677ull, 0x8899aabbccddeeffull);
	EXPECT_EQ(halves.u16(3), 0x6677u);
	EXPECT_EQ(halves.u16(4), 0x8899u);
}

TEST(SpuTargets, BranchAndLsTargets)
{
	EXPECT_EQ(spu_branch_target(0x1238, 0x0002), (0x1238u + 8u) & 0x3fffc);
	EXPECT_EQ(spu_branch_target(0x0000, 0x0001), 0x4u);
	EXPECT_EQ(spu_ls_target(0x0004, 0x0100), (0x0004u + 0x400u) & 0x3fff0);
	EXPECT_EQ(spu_ls_target(0x3fff0, 0x0004), (0x3fff0u + 0x10u) & 0x3fff0);
}

TEST(SpuLocalStore, AlignedQuadAccess)
{
	LocalStore ls;
	const VReg quad = VReg::from64(0x0001020304050607ull, 0x08090a0b0c0d0e0full);
	ls.write_quad(0x12340, quad);
	EXPECT_EQ(ls.read_quad(0x12343), quad); // unaligned read, masked to the same quad
	EXPECT_EQ(ls.read_word(0x12340), 0x00010203u);
	EXPECT_EQ(ls.read_word(0x1234c), 0x0c0d0e0fu);
}

TEST(SpuDecoder, MutatedFieldsKeepOpcodeStable)
{
	const u32 holes[] = {0x00eu, 0x114u};
	const u32 low_masks[] = {0x00000000u, 0x00000001u, 0x00100000u, 0x001fffffu};
	for (u32 hole : holes)
	{
		for (u32 low : low_masks)
		{
			const u32 word = (hole << 21) | low;
			const SpuInstruction inst = spu_decode(word);
			EXPECT_EQ(inst.op, SpuOpcode::UNK);
			EXPECT_EQ(inst.raw, word);
		}
	}

	const u32 nop = 0x40200000u;
	for (u32 bit = 0; bit < 21; ++bit)
	{
		const u32 word = nop ^ (1u << bit);
		const SpuInstruction inst = spu_decode(word);
		EXPECT_EQ(inst.op, SpuOpcode::NOP);
		EXPECT_EQ(inst.raw, word);
	}
}