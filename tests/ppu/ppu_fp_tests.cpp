#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include <gtest/gtest.h>

#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

inline u32 crf(const PpuState& s, u32 n)
{
	return s.cr_field(n);
}

// FPCR flags as read back from PpuState (documented little subset).
inline bool fl(const PpuState& s) { return s.fpscr_fl(); }
inline bool fg(const PpuState& s) { return s.fpscr_fg(); }
inline bool fe(const PpuState& s) { return s.fpscr_fe(); }
inline bool fu(const PpuState& s) { return s.fpscr_fu(); }

constexpr u64 kPosZeroBits = 0x0000000000000000ull;
constexpr u64 kNegZeroBits = 0x8000000000000000ull;
constexpr u64 kPosInfBits = 0x7ff0000000000000ull;
constexpr u64 kNegInfBits = 0xfff0000000000000ull;
constexpr u64 kQNaNBits = 0x7ff8000000000000ull;
constexpr u64 kMinDenormBits = 0x0000000000000001ull;

inline void store_be32(u8* p, u32 v)
{
	for (u32 i = 0; i < 4; ++i)
	{
		p[i] = static_cast<u8>(v >> (24 - 8 * i));
	}
}

inline void store_be64(u8* p, u64 v)
{
	for (u32 i = 0; i < 8; ++i)
	{
		p[i] = static_cast<u8>(v >> (56 - 8 * i));
	}
}

inline u32 load_be32(const u8* p)
{
	u32 v = 0;
	for (u32 i = 0; i < 4; ++i)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

inline u64 load_be64(const u8* p)
{
	u64 v = 0;
	for (u32 i = 0; i < 8; ++i)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

} // namespace

// ---------------------------------------------------------------------------
// FP arithmetic (A-form, primary 59/63)
// ---------------------------------------------------------------------------

TEST(PpuFp, ArithDouble)
{
	MemorySpace mem;
	PpuState s{mem};

	set_fpr(s, 1, 1.5);
	set_fpr(s, 2, 2.25);
	auto r = run_inst(s, fp_a_form(63, 0x15, 3, 1, 2, 0)); // fadd f3, f1, f2
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 3.75);
	EXPECT_TRUE(fg(s)); // positive, non-zero -> GT

	r = run_inst(s, fp_a_form(63, 0x14, 3, 1, 2, 0)); // fsub f3, f1, f2
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), -0.75);

	set_fpr(s, 1, 3.0);
	set_fpr(s, 2, 4.0);
	r = run_inst(s, fp_a_form(63, 0x19, 3, 1, 0, 2)); // fmul f3, f1, f2 (frc)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 12.0);

	r = run_inst(s, fp_a_form(63, 0x12, 3, 1, 2, 0)); // fdiv f3, f1, f2
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 0.75);

	r = run_inst(s, fp_a_form(63, 0x16, 3, 0, 2, 0)); // fsqrt f3, f2
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 2.0);
}

TEST(PpuFp, ArithSingle)
{
	MemorySpace mem;
	PpuState s{mem};

	set_fpr(s, 1, 0.1);
	set_fpr(s, 2, 0.2);
	auto r = run_inst(s, fp_a_form(59, 0x15, 3, 1, 2, 0)); // fadds
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FLOAT_EQ(static_cast<float>(fpr_value(s, 3)), 0.1f + 0.2f);

	set_fpr(s, 1, 2.0);
	set_fpr(s, 2, 3.0);
	r = run_inst(s, fp_a_form(59, 0x19, 3, 1, 0, 2)); // fmuls (frc)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FLOAT_EQ(static_cast<float>(fpr_value(s, 3)), 6.0f);
}

TEST(PpuFp, Fused)
{
	MemorySpace mem;
	PpuState s{mem};

	set_fpr(s, 1, 2.0);
	set_fpr(s, 2, 3.0);
	set_fpr(s, 3, 4.0);

	auto r = run_inst(s, fp_a_form(63, 0x1d, 4, 1, 2, 3)); // fmadd f4, f1, f3, f2 (frc=mult)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 4), 2.0 * 4.0 + 3.0); // 11

	r = run_inst(s, fp_a_form(63, 0x1c, 4, 1, 2, 3)); // fmsub f4, f1, f3, f2 (frc=mult)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 4), 2.0 * 4.0 - 3.0); // 5

	r = run_inst(s, fp_a_form(63, 0x1e, 4, 1, 2, 3)); // fnmsub f4, f1, f3, f2 (frc=mult)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 4), -(2.0 * 4.0 - 3.0)); // -5

	r = run_inst(s, fp_a_form(63, 0x1f, 4, 1, 2, 3)); // fnmadd f4, f1, f3, f2 (frc=mult)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 4), -(2.0 * 4.0 + 3.0)); // -11
}

TEST(PpuFp, FselFabsFnabsFnegFmrFrsp)
{
	MemorySpace mem;
	PpuState s{mem};

	// fsel f3, f1, f2, f4 : f1 >= 0 ? f4 : f2
	set_fpr(s, 1, 5.0);
	set_fpr(s, 2, 1.0);
	set_fpr(s, 4, 2.0);
	auto r = run_inst(s, fp_a_form(63, 0x17, 3, 1, 2, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 2.0);

	// negative a selects frb
	set_fpr(s, 1, -5.0);
	r = run_inst(s, fp_a_form(63, 0x17, 3, 1, 2, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 1.0);

	// -0.0 tests >= 0 true -> frc
	set_fpr(s, 1, -0.0);
	r = run_inst(s, fp_a_form(63, 0x17, 3, 1, 2, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 2.0);

	// fneg / fabs / fnabs / fmr
	set_fpr(s, 1, -3.5);
	r = run_inst(s, fp_x_form(63, 0x028, 3, 0, 1)); // fneg f3, f1
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 3.5);

	r = run_inst(s, fp_x_form(63, 0x108, 3, 0, 1)); // fabs f3, f1
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 3.5);

	r = run_inst(s, fp_x_form(63, 0x088, 3, 0, 1)); // fnabs f3, f1
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), -3.5);

	// fabs handles -0.0 -> +0.0 bit flip
	set_fpr(s, 1, -0.0);
	r = run_inst(s, fp_x_form(63, 0x108, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(0.0));

	// fmr
	set_fpr(s, 1, 42.5);
	r = run_inst(s, fp_x_form(63, 0x048, 3, 0, 1)); // fmr f3, f1
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 42.5);

	// frsp
	set_fpr(s, 1, 0.1);
	r = run_inst(s, fp_x_form(63, 0x00c, 3, 0, 1)); // frsp f3, f1
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FLOAT_EQ(static_cast<float>(fpr_value(s, 3)), 0.1f);
}

TEST(PpuFp, FresFrse)
{
	MemorySpace mem;
	PpuState s{mem};

	set_fpr(s, 1, 4.0);
	auto r = run_inst(s, fp_x_form(59, 0x18, 3, 0, 1)); // fres f3, f1
	EXPECT_TRUE(executed_ok(r));
	EXPECT_NEAR(fpr_value(s, 3), 0.25, 0.005);

	set_fpr(s, 1, 4.0);
	r = run_inst(s, fp_a_form(63, 0x1a, 3, 0, 1, 0)); // frsqrte f3, f1
	EXPECT_TRUE(executed_ok(r));
	// FRSE is an estimate (RPCS3 LUT); allow the table's error margin (~0.015).
	EXPECT_NEAR(fpr_value(s, 3), 0.5, 0.02);

	// negative input -> NaN-ish (QNaN payload from the LUT)
	set_fpr(s, 1, -4.0);
	r = run_inst(s, fp_a_form(63, 0x1a, 3, 0, 1, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(fpr_value(s, 3) != fpr_value(s, 3));
}

// ---------------------------------------------------------------------------
// FP compares and the FPSCR/CR1 interaction
// ---------------------------------------------------------------------------

TEST(PpuFp, FcmpuFcmpo)
{
	MemorySpace mem;
	PpuState s{mem};

	set_fpr(s, 1, 3.0);
	set_fpr(s, 2, 2.0);

	// fcmpu cr1, f1, f2 -> CR1 = GT, FPCC = GT
	auto r = run_inst(s, fp_x_form_cmp(63, 0x000, 1, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	// crfd must be extracted from the BF field, not forced to 0
	EXPECT_EQ(crf(s, 1), 0b0100);
	EXPECT_TRUE(fg(s));
	EXPECT_FALSE(fl(s));
	EXPECT_FALSE(fu(s));

	// fcmpu cr5 -> CR5 = LT
	r = run_inst(s, fp_x_form_cmp(63, 0x000, 5, 2, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 5), 0b1000);
	EXPECT_TRUE(fl(s));

	// NaN unordered
	set_fpr(s, 1, 0.0);
	set_fpr(s, 2, std::numeric_limits<double>::quiet_NaN());
	r = run_inst(s, fp_x_form_cmp(63, 0x000, 3, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 3), 0b0001);
	EXPECT_TRUE(fu(s));

	// fcmpo with equal operands
	set_fpr(s, 1, 2.0);
	set_fpr(s, 2, 2.0);
	r = run_inst(s, fp_x_form_cmp(63, 0x020, 6, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 6), 0b0010);
	EXPECT_TRUE(fe(s));
}

TEST(PpuFp, RecordCausesCr1)
{
	MemorySpace mem;
	PpuState s{mem};

	set_fpr(s, 1, -2.0);
	set_fpr(s, 2, 2.0);
	auto r = run_inst(s, fp_a_form(63, 0x15, 3, 1, 2, 0, true)); // fadd. f3, f1, f2
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 0.0);
	// zero result -> CR1 EQ
	EXPECT_EQ(crf(s, 1), 0b0010);

	// NaN result -> CR1 UN (SO position)
	set_fpr(s, 1, 0.0);
	set_fpr(s, 2, std::numeric_limits<double>::quiet_NaN());
	r = run_inst(s, fp_a_form(63, 0x15, 3, 1, 2, 0, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 1), 0b0001);
}

// ---------------------------------------------------------------------------
// FP load / store
// ---------------------------------------------------------------------------

TEST(PpuFp, LoadStore)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x300);
	m[0]=0x3F; m[1]=0xC0; m[2]=0x00; m[3]=0x00; // 1.5f
	// f64 12.5 = 0x4029000000000000
	m[8]=0x40; m[9]=0x29; m[10]=0x00; m[11]=0x00; m[12]=0x00; m[13]=0x00; m[14]=0x00; m[15]=0x00;

	auto r = run_inst(s, fp_d_form(0x30, 3, 0, 0x300)); // lfs f3, 0x300(0)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 1.5);

	r = run_inst(s, fp_d_form(0x32, 3, 0, 0x308)); // lfd f3, 0x308(0)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 12.5);

	// stfs f3, 0x380(0) -> float conversion writer
	set_fpr(s, 3, 2.0);
	r = run_inst(s, fp_d_form(0x34, 3, 0, 0x380));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.mem.cptr(0x380)[0], 0x40);
	EXPECT_EQ(s.mem.cptr(0x380)[1], 0x00);
	EXPECT_EQ(s.mem.cptr(0x380)[2], 0x00);
	EXPECT_EQ(s.mem.cptr(0x380)[3], 0x00);

	// stfd f3, 0x390(0)
	r = run_inst(s, fp_d_form(0x36, 3, 0, 0x390));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.mem.cptr(0x390)[0], 0x40);
	EXPECT_EQ(s.mem.cptr(0x394)[0], 0x00);

	// lfsx f3, r4 (X-form)
	s.gpr[4] = 0x300;
	r = run_inst(s, x_form(0x217, 3, 4, 5)); // lfsx f3, r4(0)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 1.5);
}

// ---------------------------------------------------------------------------
// FP conversions
// ---------------------------------------------------------------------------

TEST(PpuFp, Conversions)
{
	MemorySpace mem;
	PpuState s{mem};

	// fctiwz f3, f1 : 3.7 -> 3 (stored as double bits of the s32)
	set_fpr(s, 1, 3.7);
	auto r = run_inst(s, fp_x_form(63, 0x00f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 3.0);

	// fctidz f3, f1 : truncation toward zero
	set_fpr(s, 1, -3.7);
	r = run_inst(s, fp_x_form(63, 0x32f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), -3.0);

	// fctiw f3, f1 : round-to-nearest-even (3.7 -> 4)
	set_fpr(s, 1, 3.7);
	r = run_inst(s, fp_x_form(63, 0x00e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 4.0);

	// half-way rounds to even: 2.5 -> 2, 3.5 -> 4
	set_fpr(s, 1, 2.5);
	r = run_inst(s, fp_x_form(63, 0x00e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 2.0);

	set_fpr(s, 1, 3.5);
	r = run_inst(s, fp_x_form(63, 0x00e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 4.0);

	// fctid f3, f1 : 64-bit RNE (2^63-ish input saturates)
	set_fpr(s, 1, 9223372036854775808.0); // 2^63
	r = run_inst(s, fp_x_form(63, 0x32e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(
	    s.fpr[3],
	    fbits(static_cast<double>(std::numeric_limits<s64>::max())));

	// fcfid f3, f1 : s64 bit pattern -> double
	s.fpr[1] = 5; // integer bit pattern 5
	r = run_inst(s, fp_x_form(63, 0x34e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(fpr_value(s, 3), 5.0);
}

// ---------------------------------------------------------------------------
// MFFS / MTFSB0 / MTFSB1 / MTFSFI / MCRFS
// ---------------------------------------------------------------------------

TEST(PpuFp, MffsMtfs)
{
	MemorySpace mem;
	PpuState s{mem};

	// mffs f3 : packs fl..fu into bits 15..12
	s.fpscr_set_fpcc(true, false, false, true); // fl, fu
	auto r = run_inst(s, fp_x_form(63, 0x247, 3, 0, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], (u64{1} << 15) | (u64{1} << 12));

	// mtfsfi cr4, 0b1101 : fl/fe/fu set
	r = run_inst(s, (63u << 26) | (4u << 23) | (0b1101u << 12) | (0x086u << 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(fl(s));
	EXPECT_FALSE(fg(s));
	EXPECT_TRUE(fe(s));
	EXPECT_TRUE(fu(s));

	// mtfsb1 19 (fu) already set; mtfsb0 19 clears it
	r = run_inst(s, (63u << 26) | (19u << 21) | (0x046u << 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FALSE(fu(s));

	// mcrfs cr3, cr4 : CR3 = FPCC bits
	s.fpscr_set_fpcc(false, true, false, false);
	r = run_inst(s, (63u << 26) | (3u << 23) | (4u << 18) | (0x040u << 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 3), 0b0100);
}

TEST(PpuFp, SpecialValueArithmetic)
{
	MemorySpace mem;
	PpuState s{mem};

	s.fpr[1] = kPosInfBits;
	set_fpr(s, 2, 1.0);
	auto r = run_inst(s, fp_a_form(63, 0x15, 3, 1, 2, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kPosInfBits);

	s.fpr[2] = kPosInfBits;
	r = run_inst(s, fp_a_form(63, 0x14, 3, 1, 2, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(std::isnan(fpr_value(s, 3)));
	EXPECT_TRUE(fu(s));

	s.fpr[1] = kPosZeroBits;
	set_fpr(s, 2, -1.0);
	r = run_inst(s, fp_a_form(63, 0x19, 3, 1, 0, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kNegZeroBits);

	set_fpr(s, 1, 1.0);
	s.fpr[2] = kPosZeroBits;
	r = run_inst(s, fp_a_form(63, 0x12, 3, 1, 2, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kPosInfBits);

	s.fpr[1] = kNegZeroBits;
	r = run_inst(s, fp_x_form(63, 0x16, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kNegZeroBits);

	s.fpr[1] = kQNaNBits;
	set_fpr(s, 2, 1.0);
	set_fpr(s, 4, 2.0);
	r = run_inst(s, fp_a_form(63, 0x17, 3, 1, 2, 4));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(1.0));

	s.fpr[1] = kQNaNBits;
	set_fpr(s, 2, 1.0);
	r = run_inst(s, fp_a_form(63, 0x15, 3, 1, 2, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(std::isnan(fpr_value(s, 3)));

	s.fpr[1] = kPosZeroBits;
	s.fpr[2] = kNegZeroBits;
	r = run_inst(s, fp_x_form_cmp(63, 0x000, 3, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 3), 0b0010);
	EXPECT_TRUE(fe(s));

	s.fpr[1] = kQNaNBits;
	r = run_inst(s, fp_x_form_cmp(63, 0x000, 4, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 4), 0b0001);
	EXPECT_TRUE(fu(s));
}

TEST(PpuFp, RoundingAndFusedSingleEdges)
{
	MemorySpace mem;
	PpuState s{mem};

	const double below_tie = 1.0 + std::ldexp(1.0, -24);
	set_fpr(s, 1, below_tie);
	auto r = run_inst(s, fp_x_form(63, 0x00c, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(1.0));

	const double above_tie = 1.0 + 3.0 * std::ldexp(1.0, -24);
	set_fpr(s, 1, above_tie);
	r = run_inst(s, fp_x_form(63, 0x00c, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(static_cast<float>(above_tie))));

	s.fpr[1] = kMinDenormBits;
	r = run_inst(s, fp_x_form(63, 0x00c, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kPosZeroBits);

	s.fpr[1] = kNegInfBits;
	r = run_inst(s, fp_x_form(63, 0x00c, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kNegInfBits);

	const double a = 1.0000001192092896;
	const double b = 1.0000001192092896;
	const double c = -1.0;
	set_fpr(s, 1, a);
	set_fpr(s, 2, c);
	set_fpr(s, 3, b);

	const double fmadd_expected = static_cast<double>(static_cast<float>(std::fma(a, b, c)));
	r = run_inst(s, fp_a_form(59, 0x1d, 4, 1, 2, 3));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[4], fbits(fmadd_expected));

	const double fmsub_expected = static_cast<double>(static_cast<float>(std::fma(a, b, -c)));
	r = run_inst(s, fp_a_form(59, 0x1c, 4, 1, 2, 3));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[4], fbits(fmsub_expected));

	const double fnmsub_expected = static_cast<double>(static_cast<float>(-std::fma(a, b, -c)));
	r = run_inst(s, fp_a_form(59, 0x1e, 4, 1, 2, 3));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[4], fbits(fnmsub_expected));

	const double fnmadd_expected = static_cast<double>(static_cast<float>(-std::fma(a, b, c)));
	r = run_inst(s, fp_a_form(59, 0x1f, 4, 1, 2, 3));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[4], fbits(fnmadd_expected));
}

TEST(PpuFp, ConversionSaturationEdges)
{
	MemorySpace mem;
	PpuState s{mem};

	s.fpr[1] = kPosInfBits;
	auto r = run_inst(s, fp_x_form(63, 0x00f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(std::numeric_limits<s32>::max())));

	s.fpr[1] = kNegInfBits;
	r = run_inst(s, fp_x_form(63, 0x00f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(std::numeric_limits<s32>::min())));

	s.fpr[1] = kQNaNBits;
	r = run_inst(s, fp_x_form(63, 0x00e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(std::numeric_limits<s32>::min())));

	s.fpr[1] = kNegZeroBits;
	r = run_inst(s, fp_x_form(63, 0x00f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kPosZeroBits);

	s.fpr[1] = kPosInfBits;
	r = run_inst(s, fp_x_form(63, 0x32f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(std::numeric_limits<s64>::max())));

	s.fpr[1] = kNegInfBits;
	r = run_inst(s, fp_x_form(63, 0x32f, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(std::numeric_limits<s64>::min())));

	s.fpr[1] = static_cast<u64>(std::numeric_limits<s64>::max());
	r = run_inst(s, fp_x_form(63, 0x34e, 3, 0, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], fbits(static_cast<double>(std::numeric_limits<s64>::max())));
}

TEST(PpuFp, LoadStoreSpecialBitPatterns)
{
	MemorySpace mem;
	PpuState s{mem};

	u8* m = s.mem.ptr(0x300);
	store_be64(m, kQNaNBits);
	store_be32(m + 8, 0x80000000u);
	auto r = run_inst(s, fp_d_form(0x32, 3, 0, 0x300));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[3], kQNaNBits);

	r = run_inst(s, fp_d_form(0x30, 4, 0, 0x308));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.fpr[4], kNegZeroBits);

	s.fpr[5] = kPosInfBits;
	r = run_inst(s, fp_d_form(0x34, 5, 0, 0x380));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(load_be32(s.mem.cptr(0x380)), 0x7f800000u);

	s.fpr[6] = kMinDenormBits;
	r = run_inst(s, fp_d_form(0x36, 6, 0, 0x390));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(load_be64(s.mem.cptr(0x390)), kMinDenormBits);

	r = run_inst(s, fp_d_form(0x34, 6, 0, 0x398));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(load_be32(s.mem.cptr(0x398)), 0u);
}
