#include <bit>
#include <cstdint>

#include <gtest/gtest.h>

#include "test_helpers.h"

using namespace cellforge::spu;
using namespace cellforge::spu::testutil;

namespace {

VReg from_words(u32 w0, u32 w1, u32 w2, u32 w3)
{
	VReg r;
	r.set_u32(0, w0);
	r.set_u32(1, w1);
	r.set_u32(2, w2);
	r.set_u32(3, w3);
	return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Word addition / subtraction
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, WordAddSubtract)
{
	SpuState st;
	st.r[10] = from_words(0x00000001, 0x7FFFFFFF, 0xFFFFFFFE, 0x00000000);
	st.r[11] = from_words(0x00000001, 0x00000001, 0x00000000, 0xFFFFFFFF);

	run_inst(st, enc3(SpuOpcode::A, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0x00000002, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF));

	run_inst(st, enc3(SpuOpcode::SF, 13, 10, 11));
	EXPECT_EQ(st.r[13], from_words(0x00000000, 0x80000002, 0x00000002, 0xFFFFFFFF));

	// AI adds a sign-extended 10-bit immediate to every word.
	st.r[10] = VReg::from32r(0x00000005);
	run_inst(st, enc_rri(SpuOpcode::AI, 12, 10, static_cast<u32>(-2), 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00000003));

	st.r[10] = VReg::from32r(0x80000000); // wraps to 0x7FFFFFFE
	run_inst(st, enc_rri(SpuOpcode::AI, 12, 10, static_cast<u32>(-2), 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0x7FFFFFFE));

	// SFI: rt = si10 - ra
	st.r[10] = VReg::from32r(0x00000005);
	run_inst(st, enc_rri(SpuOpcode::SFI, 12, 10, static_cast<u32>(-2), 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFF9));
}

TEST(SpuArithmetic, HalfAddSubtract)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x7FFF7FFF);
	st.r[11] = VReg::from32r(0x00010001);

	run_inst(st, enc3(SpuOpcode::AH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x80008000));

	run_inst(st, enc3(SpuOpcode::SFH, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0x80028002)); // 0x0001 - 0x7FFF = 0x8002

	st.r[10] = VReg::from32r(0x00010001);
	run_inst(st, enc_rri(SpuOpcode::AHI, 12, 10, 0x0020, 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00210021));

	st.r[10] = VReg::from32r(0x00000005);
	run_inst(st, enc_rri(SpuOpcode::SFHI, 13, 10, 0x0000, 10));
	EXPECT_EQ(st.r[13], VReg::from32r(0x0000FFFB)); // hws: 0-0, 0-5
}

// ---------------------------------------------------------------------------
// Carry / borrow generation
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, CarryGenerate)
{
	SpuState st;

	// CG: carry out of word add.
	st.r[10] = VReg::from32r(0xFFFFFFFF);
	st.r[11] = VReg::from32r(0x00000001);
	run_inst(st, enc3(SpuOpcode::CG, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(1));

	st.r[10] = VReg::from32r(0x7FFFFFFF);
	st.r[11] = VReg::from32r(0x80000000);
	run_inst(st, enc3(SpuOpcode::CG, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	st.r[10] = VReg::from32r(0x80000000);
	st.r[11] = VReg::from32r(0x80000000);
	run_inst(st, enc3(SpuOpcode::CG, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(1));

	// CGX: carry include the incoming bit from the rt field.
	st.r[13] = VReg::from32r(1);
	run_inst(st, enc3(SpuOpcode::CGX, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(1)); // 1 + 0x80000000 + 0x80000000

	st.r[10] = VReg::from32r(0x7FFFFFFF);
	st.r[11] = VReg::from32r(0x7FFFFFFF);
	st.r[13] = VReg::from32r(1);
	run_inst(st, enc3(SpuOpcode::CGX, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0));
}

TEST(SpuArithmetic, ExtendAddSubtract)
{
	SpuState st;

	// ADDX: rt += ra + rb + (rt & 1), using the previous rt as carry-in.
	st.r[10] = VReg::from32r(0x00000005);
	st.r[11] = VReg::from32r(0x00000007);
	st.r[12] = VReg::from32r(0x00000003);
	run_inst(st, enc3(SpuOpcode::ADDX, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x0000000D)); // 5 + 7 + 1

	st.r[12] = VReg::from32r(0x00000002);
	run_inst(st, enc3(SpuOpcode::ADDX, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x0000000C)); // 5 + 7 + 0

	// SFX: rt = rb - ra - (1 - (rt & 1)).
	st.r[10] = VReg::from32r(0x00000003);
	st.r[11] = VReg::from32r(0x0000000A);
	st.r[12] = VReg::from32r(0x00000002);
	run_inst(st, enc3(SpuOpcode::SFX, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00000006)); // 10 - 3 - 1
}

TEST(SpuArithmetic, BorrowGenerate)
{
	SpuState st;

	// BG: ra <= rb.
	st.r[10] = VReg::from32r(0x00000005);
	st.r[11] = VReg::from32r(0x00000005);
	run_inst(st, enc3(SpuOpcode::BG, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(1));

	st.r[10] = VReg::from32r(0x00000006);
	run_inst(st, enc3(SpuOpcode::BG, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	st.r[10] = VReg::from32r(0x00000000);
	st.r[11] = VReg::from32r(0xFFFFFFFF);
	run_inst(st, enc3(SpuOpcode::BG, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(1));

	// BGX: rb - ra - (1 - carryin) >= 0, carryin = old rt & 1.
	st.r[10] = VReg::from32r(0x00000003);
	st.r[11] = VReg::from32r(0x0000000A);
	st.r[12] = VReg::from32r(0x00000001);
	run_inst(st, enc3(SpuOpcode::BGX, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(1));

	st.r[12] = VReg::from32r(0x00000002);
	run_inst(st, enc3(SpuOpcode::BGX, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(1)); // 10 - 3 - 1 = 6 >= 0
}

// ---------------------------------------------------------------------------
// Word-width logical operations
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, WordLogic)
{
	SpuState st;
	const u32 a = 0x0FFFF000u;
	const u32 b = 0x00FF00FFu;
	st.r[10] = VReg::from32r(a);
	st.r[11] = VReg::from32r(b);

	run_inst(st, enc3(SpuOpcode::AND, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(a & b));

	run_inst(st, enc3(SpuOpcode::OR, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(a | b));

	run_inst(st, enc3(SpuOpcode::XOR, 14, 10, 11));
	EXPECT_EQ(st.r[14], VReg::from32r(a ^ b));

	run_inst(st, enc3(SpuOpcode::NAND, 15, 10, 11));
	EXPECT_EQ(st.r[15], VReg::from32r(~(a & b)));

	run_inst(st, enc3(SpuOpcode::NOR, 16, 10, 11));
	EXPECT_EQ(st.r[16], VReg::from32r(~(a | b)));

	run_inst(st, enc3(SpuOpcode::EQV, 17, 10, 11));
	EXPECT_EQ(st.r[17], VReg::from32r(~(a ^ b)));

	run_inst(st, enc3(SpuOpcode::ANDC, 18, 10, 11));
	EXPECT_EQ(st.r[18], VReg::from32r(a & ~b));

	run_inst(st, enc3(SpuOpcode::ORC, 19, 10, 11));
	EXPECT_EQ(st.r[19], VReg::from32r(a | ~b));

	// ORX: OR across all four words of a single register (ra here).
	st.r[10] = from_words(0x00000001, 0x00000002, 0x00000004, 0x80000000);
	run_inst(st, enc3(SpuOpcode::ORX, 20, 10, 11));
	EXPECT_EQ(st.r[20], VReg::from32r(0x80000007));
}

TEST(SpuArithmetic, WordLogicImmediate)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x123456F8);

	// ANDI/ORI/XORI: 10-bit sign-extended immediate.
	run_inst(st, enc_rri(SpuOpcode::ANDI, 11, 10, static_cast<u32>(-1), 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0x123456F8));

	run_inst(st, enc_rri(SpuOpcode::ANDI, 11, 10, static_cast<u32>(-16), 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0x123456F0));

	run_inst(st, enc_rri(SpuOpcode::ORI, 12, 10, 0x0009, 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0x123456F9));

	run_inst(st, enc_rri(SpuOpcode::XORI, 13, 10, 0x00FF, 10));
	EXPECT_EQ(st.r[13], VReg::from32r(0x12345607));
}

TEST(SpuArithmetic, HalfByteLogic)
{
	SpuState st;
	st.r[10] = VReg::from32r(0xFFFF3333);
	run_inst(st, enc_rri(SpuOpcode::ANDHI, 11, 10, 0x0123, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0x01230123));

	st.r[10] = VReg::from32r(0x00010001);
	run_inst(st, enc_rri(SpuOpcode::ORHI, 11, 10, 0x0003, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0x00030003));

	st.r[10] = VReg::from32r(0x0F0F0F0F);
	run_inst(st, enc_rri(SpuOpcode::XORHI, 11, 10, 0x00FF, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0x0FF00FF0));

	// ANDBI/ORBI/XORBI use the raw 8-bit immediate (bits 14..21).
	st.r[10] = VReg::from32r(0xFF7F0080);
	run_inst(st, enc_rri(SpuOpcode::ANDBI, 11, 10, 0x80, 8));
	EXPECT_EQ(st.r[11], VReg::from32r(0x80000080));

	st.r[10] = VReg::from32r(0x0F0F0F0F);
	run_inst(st, enc_rri(SpuOpcode::ORBI, 11, 10, 0xF0, 8));
	EXPECT_EQ(st.r[11], VReg::from32r(0xFFFFFFFF));

	run_inst(st, enc_rri(SpuOpcode::XORBI, 12, 10, 0x0F, 8));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00000000));
}

// ---------------------------------------------------------------------------
// Word rotate / shift
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, WordRotateShift)
{
	SpuState st;
	const u32 v = 0x80000001u;

	// ROT: rotate left by rb & 0x1f.
	st.r[10] = VReg::from32r(v);
	st.r[11] = VReg::from32r(0x00000003);
	run_inst(st, enc3(SpuOpcode::ROT, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(std::rotl(v, 3)));

	// ROTM: rotate right; rb field not sign-extended to 32, negative encoded.
	st.r[10] = VReg::from32r(0x90000001);
	st.r[11] = VReg::from32r(0xFFFFFFFD); // -3: shamt = (0 - rb) & 0x3f = 3
	run_inst(st, enc3(SpuOpcode::ROTM, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x12000000)); // 0x90000001 >> 3

	// ROTMA: arithmetic shift right.
	run_inst(st, enc3(SpuOpcode::ROTMA, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0xF2000000u));

	// SHL: shift left by rb & 0x3f.
	st.r[10] = VReg::from32r(0x00000001);
	st.r[11] = VReg::from32r(0x00000005);
	run_inst(st, enc3(SpuOpcode::SHL, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00000020));

	st.r[11] = VReg::from32r(0x0000003F);
	run_inst(st, enc3(SpuOpcode::SHL, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0x00000000)); // 1 << 63 truncated to 32
}

TEST(SpuArithmetic, WordRotateShiftImmediate)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x80000001);

	run_inst(st, enc_rri(SpuOpcode::ROTI, 11, 10, 0x0003, 7));
	EXPECT_EQ(st.r[11], VReg::from32r(std::rotl(0x80000001u, 3)));

	st.r[10] = VReg::from32r(0x90000001);
	run_inst(st, enc_rri(SpuOpcode::ROTMI, 11, 10, 0x003D, 7)); // (0-61)&0x3f == 3
	EXPECT_EQ(st.r[11], VReg::from32r(0x12000000));

	run_inst(st, enc_rri(SpuOpcode::ROTMAI, 12, 10, 0x003D, 7));
	EXPECT_EQ(st.r[12], VReg::from32r(0xF2000000u));

	st.r[10] = VReg::from32r(0x00000001);
	run_inst(st, enc_rri(SpuOpcode::SHLI, 11, 10, 0x0005, 7));
	EXPECT_EQ(st.r[11], VReg::from32r(0x00000020));
}

TEST(SpuArithmetic, HalfRotateShift)
{
	SpuState st;

	st.r[10] = VReg::from32r(0x80018001);
	st.r[11] = VReg::from32r(0x00010001);
	run_inst(st, enc3(SpuOpcode::ROTH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00030003)); // rotl16(0x8001, 1)

	st.r[10] = VReg::from32r(0x90069006);
	st.r[11] = VReg::from32r(0xFFFDFFFD); // -3: shamt = (0-rb)&0x1f = 3
	run_inst(st, enc3(SpuOpcode::ROTHM, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x12001200)); // 0x9006 >> 3

	run_inst(st, enc3(SpuOpcode::ROTMAH, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0xF200F200u)); // arithmetic >> 3

	st.r[10] = VReg::from32r(0x00010001);
	st.r[11] = VReg::from32r(0x00050005);
	run_inst(st, enc3(SpuOpcode::SHLH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00200020));

	st.r[10] = VReg::from32r(0x80018001);
	run_inst(st, enc_rri(SpuOpcode::ROTHI, 12, 10, 0x0001, 7));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00030003));

	st.r[10] = VReg::from32r(0x90069006);
	run_inst(st, enc_rri(SpuOpcode::ROTHMI, 12, 10, 0x003D, 7));
	EXPECT_EQ(st.r[12], VReg::from32r(0x12001200));

	run_inst(st, enc_rri(SpuOpcode::ROTMAHI, 13, 10, 0x003D, 7));
	EXPECT_EQ(st.r[13], VReg::from32r(0xF200F200u));

	st.r[10] = VReg::from32r(0x00010001);
	run_inst(st, enc_rri(SpuOpcode::SHLHI, 12, 10, 0x0005, 7));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00200020));
}

TEST(SpuArithmetic, QuadByteShift)
{
	SpuState st;
	const VReg a = VReg::from64(0x0001020304050607ull, 0x08090A0B0C0D0E0Full);
	const VReg rotated_left = VReg::from64(0x030405060708090Aull, 0x0B0C0D0E0F000102ull);
	const VReg shifted_left = VReg::from64(0x030405060708090Aull, 0x0B0C0D0E0F000000ull);
	const VReg rotated_masked = VReg::from64(0x0000000001020304ull, 0x05060708090A0B0Cull);
	st.r[10] = a;

	run_inst(st, enc_rri(SpuOpcode::ROTQBYI, 11, 10, 0x0003, 7));
	EXPECT_EQ(st.r[11], rotated_left);

	run_inst(st, enc_rri(SpuOpcode::SHLQBYI, 12, 10, 0x0003, 7));
	EXPECT_EQ(st.r[12], shifted_left);

	run_inst(st, enc_rri(SpuOpcode::ROTQMBYI, 13, 10, 0x001d, 7));
	EXPECT_EQ(st.r[13], rotated_masked);

	st.r[11] = VReg::from32r(0x00000003);
	run_inst(st, enc3(SpuOpcode::SHLQBY, 12, 10, 11));
	EXPECT_EQ(st.r[12], shifted_left);
	run_inst(st, enc3(SpuOpcode::ROTQBY, 13, 10, 11));
	EXPECT_EQ(st.r[13], rotated_left);

	st.r[11] = VReg::from32r(0x00000018);
	run_inst(st, enc3(SpuOpcode::SHLQBYBI, 12, 10, 11));
	EXPECT_EQ(st.r[12], shifted_left);
	run_inst(st, enc3(SpuOpcode::ROTQBYBI, 13, 10, 11));
	EXPECT_EQ(st.r[13], rotated_left);

	st.r[11] = VReg::from32r(0x000000e8);
	run_inst(st, enc3(SpuOpcode::ROTQMBYBI, 13, 10, 11));
	EXPECT_EQ(st.r[13], rotated_masked);

	st.r[11] = VReg::from32r(0xfffffffd);
	run_inst(st, enc3(SpuOpcode::ROTQMBY, 13, 10, 11));
	EXPECT_EQ(st.r[13], rotated_masked);
}

// ---------------------------------------------------------------------------
// Compare operations
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, SignedCompare)
{
	SpuState st;
	st.r[10] = from_words(0x00000001, 0x80000000, 0xFFFFFFFF, 0x00000000);
	st.r[11] = from_words(0x00000002, 0x00000001, 0xFFFFFFFE, 0x00000000);

	run_inst(st, enc3(SpuOpcode::CGT, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0, 0, 0xFFFFFFFF, 0));

	// CGTH: full-width signed compare; rb = splat 0x00000000 (hws 0).
	st.r[10] = VReg::from32r(0x00010001);
	st.r[11] = VReg::from32r(0x00000000);
	run_inst(st, enc3(SpuOpcode::CGTH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0x8FFF8FFF); // hws -28673
	run_inst(st, enc3(SpuOpcode::CGTH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	// CGTB: per-byte signed compare.
	st.r[10] = VReg::from32r(0x80010F80);
	st.r[11] = VReg::from32r(0x0001F07F);
	run_inst(st, enc3(SpuOpcode::CGTB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x0000FF00)); // bytes: 00 00 FF 00
}

TEST(SpuArithmetic, SignedCompareImmediate)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x00000005);
	run_inst(st, enc_rri(SpuOpcode::CGTI, 11, 10, 0x0000, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0xFFFFFFF6); // -10
	run_inst(st, enc_rri(SpuOpcode::CGTI, 11, 10, 0x0000, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0));

	st.r[10] = VReg::from32r(0x00100010);
	run_inst(st, enc_rri(SpuOpcode::CGTHI, 11, 10, 0x0040, 10)); // si10 = 64
	EXPECT_EQ(st.r[11], VReg::from32r(0)); // 16 > 64 false

	st.r[10] = VReg::from32r(0x00800080);
	run_inst(st, enc_rri(SpuOpcode::CGTHI, 11, 10, 0x0000, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0x20010020);
	run_inst(st, enc_rri(SpuOpcode::CGTBI, 11, 10, 0x0F, 8));
	EXPECT_EQ(st.r[11], VReg::from32r(0xFF0000FF));
}

TEST(SpuArithmetic, UnsignedCompare)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x80000000);
	st.r[11] = VReg::from32r(0x00000001);
	run_inst(st, enc3(SpuOpcode::CLGT, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0x00000001);
	run_inst(st, enc3(SpuOpcode::CLGT, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	// CLGTH: unsigned halfword; ra hws (1,FFFF,2,0, 1,0,3,1) vs rb hws 2.
	st.r[10] = VReg::from64(0x0001FFFF00020000ull, 0x0001000000030001ull);
	st.r[11] = VReg::from32r(0x00020002);
	run_inst(st, enc3(SpuOpcode::CLGTH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from64(0x0000FFFF00000000ull, 0x00000000FFFF0000ull));

	st.r[10] = VReg::from32r(0x80808080);
	st.r[11] = VReg::from32r(0x80808080);
	run_inst(st, enc3(SpuOpcode::CLGTB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	st.r[10] = VReg::from32r(0xFFFFFFFF);
	st.r[11] = VReg::from32r(0x7F7F7F7F);
	run_inst(st, enc3(SpuOpcode::CLGTB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from64(0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull));
}

TEST(SpuArithmetic, UnsignedCompareImmediate)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x80000000);
	run_inst(st, enc_rri(SpuOpcode::CLGTI, 11, 10, 0x0000, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0x0001FFFF);
	run_inst(st, enc_rri(SpuOpcode::CLGTHI, 11, 10, 0x0000, 10));
	EXPECT_EQ(st.r[11], VReg::from32r(0xFFFFFFFF)); // both halfwords > 0
}

TEST(SpuArithmetic, EqualCompare)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x12345678);
	st.r[11] = VReg::from32r(0x12345678);
	run_inst(st, enc3(SpuOpcode::CEQ, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

	st.r[11] = VReg::from32r(0x12345679);
	run_inst(st, enc3(SpuOpcode::CEQ, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	st.r[10] = VReg::from64(0x00010001000DFFFFull, 0x00010001000DFFFFull);
	st.r[11] = VReg::from64(0x00010001000EFFFFull, 0x00010001000EFFFFull);
	run_inst(st, enc3(SpuOpcode::CEQH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from64(0xFFFFFFFF0000FFFFull, 0xFFFFFFFF0000FFFFull));

	st.r[10] = VReg::from32r(0xAABBCCDD);
	st.r[11] = VReg::from32r(0xAABBCCDE);
	run_inst(st, enc3(SpuOpcode::CEQB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFF00));

	st.r[10] = VReg::from32r(0xFFFFFFF7);
	run_inst(st, enc_rri(SpuOpcode::CEQI, 12, 10, static_cast<u32>(-9), 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0x002F002F);
	run_inst(st, enc_rri(SpuOpcode::CEQHI, 12, 10, 0x002F, 10));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

	st.r[10] = VReg::from32r(0x2F5A6B7C);
	run_inst(st, enc_rri(SpuOpcode::CEQBI, 12, 10, 0x2F, 8));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFF000000));
}

// ---------------------------------------------------------------------------
// Halt-on-condition
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, HaltOnCondition)
{
	SpuState st;
	st.r[10] = from_words(0, 0, 0, 0x0000000A);
	st.r[11] = from_words(0, 0, 0, 0x00000005);

	run_inst(st, enc3(SpuOpcode::HGT, 12, 10, 11));
	EXPECT_TRUE(st.halted);

	st.clear();
	st.r[10] = from_words(0, 0, 0, 0x0000000A);
	st.r[11] = from_words(0, 0, 0, 0x00000014);
	run_inst(st, enc3(SpuOpcode::HGT, 12, 10, 11));
	EXPECT_FALSE(st.halted);

	st.clear();
	st.r[10] = from_words(0, 0, 0, 0xFFFFFFFF); // unsigned large
	run_inst(st, enc_rri(SpuOpcode::HLGTI, 12, 10, 0x0000, 10));
	EXPECT_TRUE(st.halted);

	st.clear();
	st.r[10] = from_words(0, 0, 0, 0x00000007);
	run_inst(st, enc_rri(SpuOpcode::HGTI, 12, 10, 0x0007, 10));
	EXPECT_FALSE(st.halted);

	st.clear();
	st.r[10] = from_words(0, 0, 0, 0x00000007);
	st.r[11] = from_words(0, 0, 0, 0x00000007);
	run_inst(st, enc3(SpuOpcode::HEQ, 12, 10, 11));
	EXPECT_TRUE(st.halted);
}

// ---------------------------------------------------------------------------
// Multiply family
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, Multiply)
{
	SpuState st;

	// MPY: signed low-16 products.
	st.r[10] = VReg::from32r(0x00000007);
	st.r[11] = VReg::from32r(0x0000000B);
	run_inst(st, enc3(SpuOpcode::MPY, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(77));

	st.r[10] = VReg::from32r(0x8000FFFF); // low16 = -1
	run_inst(st, enc3(SpuOpcode::MPY, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(static_cast<u32>(-11)));

	// MPYU: unsigned low-16 products.
	st.r[10] = VReg::from32r(0x00000007);
	run_inst(st, enc3(SpuOpcode::MPYU, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(77));

	st.r[10] = VReg::from32r(0x8000FFFF); // low16 = 65535
	run_inst(st, enc3(SpuOpcode::MPYU, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(65535u * 11));

	// MPYI: signed 16-bit lsb of si10.
	st.r[10] = VReg::from32r(0x00000004);
	run_inst(st, enc_rri(SpuOpcode::MPYI, 12, 10, 0x0003, 10));
	EXPECT_EQ(st.r[12], VReg::from32r(12));

	// MPYUI: unsigned.
	run_inst(st, enc_rri(SpuOpcode::MPYUI, 13, 10, 0x0003, 10));
	EXPECT_EQ(st.r[13], VReg::from32r(12));
}

TEST(SpuArithmetic, MultiplyHalf)
{
	SpuState st;

	// MPYH: signed hi16(ra) * signed lo16(rb), result s16 << 16.
	st.r[10] = VReg::from32r(0x00040000);
	st.r[11] = VReg::from32r(0x00000003);
	run_inst(st, enc3(SpuOpcode::MPYH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x000C0000));

	st.r[10] = VReg::from32r(0xFFFF0000); // hi16 = -1
	run_inst(st, enc3(SpuOpcode::MPYH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFD0000));

	// MPYHH: signed hi16 products.
	st.r[10] = VReg::from32r(0x00030000);
	st.r[11] = VReg::from32r(0x00050000);
	run_inst(st, enc3(SpuOpcode::MPYHH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(15));

	// MPYHHU: unsigned hi16 products.
	st.r[10] = VReg::from32r(0xFFFF0000);
	st.r[11] = VReg::from32r(0x00010000);
	run_inst(st, enc3(SpuOpcode::MPYHHU, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(65535));

	// MPYS: truncate s16(low32(product) >> 16) of the full 32-bit product.
	st.r[10] = VReg::from32r(0x00008000); // -32768
	st.r[11] = VReg::from32r(0x00000003);
	run_inst(st, enc3(SpuOpcode::MPYS, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFE)); // -2
}

TEST(SpuArithmetic, MultiplyAccumulate)
{
	SpuState st;

	// MPYHHA: rt += signed hi16 product.
	st.r[10] = VReg::from32r(0x00030000);
	st.r[11] = VReg::from32r(0x00020000);
	st.r[12] = VReg::from32r(0x00000005);
	run_inst(st, enc3(SpuOpcode::MPYHHA, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(11));

	// MPYHHAU: rt += unsigned hi16 product.
	st.r[10] = VReg::from32r(0xFFFF0000); // 65535
	st.r[11] = VReg::from32r(0x00020000); // 2
	st.r[12] = VReg::from32r(0x00000005);
	run_inst(st, enc3(SpuOpcode::MPYHHAU, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(5 + 65535 * 2));

	// MPYA (4-operand): rt4 = rc + signed low-16 products.
	st.r[10] = VReg::from32r(0x00000007);
	st.r[11] = VReg::from32r(0x0000000B);
	st.r[6] = VReg::from32r(0x00000005); // rc
	run_inst(st, enc4(SpuOpcode::MPYA, 12, 10, 11, 6));
	EXPECT_EQ(st.r[12], VReg::from32r(82));
}

// ---------------------------------------------------------------------------
// Byte-oriented operations
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, ByteArithmetic)
{
	SpuState st;

	st.r[10] = VReg::from32r(0xFF000080);
	st.r[11] = VReg::from32r(0x01100100);
	run_inst(st, enc3(SpuOpcode::ABSDB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFE100180));

	st.r[10] = VReg::from32r(0x02030A0B);
	st.r[11] = VReg::from32r(0x04050C0D);
	run_inst(st, enc3(SpuOpcode::AVGB, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0x03040B0C));

	st.r[10] = VReg::from64(0x0102030405060708ull, 0x0000000000000000ull);
	st.r[11] = VReg::from64(0x0001000100010001ull, 0x0000000000000000ull);
	run_inst(st, enc3(SpuOpcode::SUMB, 14, 10, 11));
	EXPECT_EQ(st.r[14], VReg::from64(0x00040008000C0010ull, 0x0000000000000000ull));
}

TEST(SpuArithmetic, CountBits)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x00000001);
	run_inst(st, enc3(SpuOpcode::CLZ, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(31));

	st.r[10] = VReg::from32r(0x80000000);
	run_inst(st, enc3(SpuOpcode::CLZ, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	st.r[10] = VReg::from32r(0x00010000);
	run_inst(st, enc3(SpuOpcode::CLZ, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(15));

	st.r[10] = VReg::from32r(0xFF0F8080);
	run_inst(st, enc3(SpuOpcode::CNTB, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from32r(0x08040101));
}

TEST(SpuArithmetic, SignExtend)
{
	SpuState st;

	st.r[10] = VReg::from32r(0x80FF7F00);
	run_inst(st, enc3(SpuOpcode::XSBH, 12, 10, 11));
	// XSBH sign-extends the even-indexed bytes (each byte 2i -> halfword i).
	// bytes: 80 FF 7F 00 -> hws: FF80 007F FF80 007F per word.
	EXPECT_EQ(st.r[12], VReg::from32r(0xFF80007F));

	st.r[10] = VRegBuilder().w0(0x00008000).w1(0x00007FFF);
	run_inst(st, enc3(SpuOpcode::XSHW, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0xFFFF8000, 0x00007FFF, 0x00000000, 0x00000000));

	st.r[10] = from_words(0x80000000, 0x00000000, 0x00000005, 0x00000000);
	run_inst(st, enc3(SpuOpcode::XSWD, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from64(0xFFFFFFFF80000000ull, 0x0000000000000005ull));
}

// ---------------------------------------------------------------------------
// Gather / form operations
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, Gather)
{
	SpuState st;

	st.r[10] = from_words(0x80000000, 0x00000001, 0x80000005, 0x00001000);
	run_inst(st, enc3(SpuOpcode::GB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x00000005));

	st.r[10] = VReg::from64(0x8000800080008000ull, 0x8000800080008000ull);
	run_inst(st, enc3(SpuOpcode::GBH, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x000000FF));

	st.r[10] = VReg::from64(0x8080808080808080ull, 0x8080808080808080ull);
	run_inst(st, enc3(SpuOpcode::GBB, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x0000FFFF));
}

TEST(SpuArithmetic, FormMasks)
{
	SpuState st;

	st.r[10] = from_words(0, 0, 0, 0x00000005);
	run_inst(st, enc3(SpuOpcode::FSM, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0xFFFFFFFF, 0, 0xFFFFFFFF, 0));

	run_inst(st, enc3(SpuOpcode::FSMH, 13, 10, 11));
	EXPECT_EQ(st.r[13], from_words(0xFFFF0000, 0xFFFF0000, 0x00000000, 0x00000000));

	run_inst(st, enc3(SpuOpcode::FSMB, 14, 10, 11));
	EXPECT_EQ(st.r[14], from_words(0xFF00FF00, 0x00000000, 0x00000000, 0x00000000));

	// FSMBI uses the 16-bit immediate directly; bits cover bytes 0..15.
	run_inst(st, enc_ri16(SpuOpcode::FSMBI, 15, 0x00AA));
	EXPECT_EQ(st.r[15], VReg::from64(0x00FF00FF00FF00FFull, 0x0000000000000000ull));
}

// ---------------------------------------------------------------------------
// Instruction stream sequencing through the interpreter
// ---------------------------------------------------------------------------

TEST(SpuArithmetic, ProgramSequencing)
{
	SpuState st;
	// r10 = 3; r11 = r10 + 1; r12 = r10 + r11; stop
	st.ls.write_word(0x00, enc_ri16(SpuOpcode::IL, 10, 0x0003));
	st.ls.write_word(0x04, enc_rri(SpuOpcode::AI, 11, 10, 0x0001, 10));
	st.ls.write_word(0x08, enc3(SpuOpcode::A, 12, 10, 11));
	st.ls.write_word(0x0C, 0x00000000); // stop

	st.pc = 0;
	const SpuRunResult r = spu_run(st, 8);

	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.steps, 4u);
	EXPECT_EQ(st.r[10], VReg::from32r(3));
	EXPECT_EQ(st.r[11], VReg::from32r(4));
	EXPECT_EQ(st.r[12], VReg::from32r(7));
	EXPECT_EQ(st.pc, 0x10);
}