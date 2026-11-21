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

constexpr u32 kF32PosZeroBits = 0x00000000u;
constexpr u32 kF32NegZeroBits = 0x80000000u;
constexpr u32 kF32OneBits = 0x3f800000u;
constexpr u32 kF32NegOneBits = 0xbf800000u;
constexpr u32 kF32PosInfBits = 0x7f800000u;
constexpr u32 kF32NegInfBits = 0xff800000u;
constexpr u32 kF32QNaNBits = 0x7fc00000u;

inline bool is_nan_word(u32 bits)
{
	return (bits & 0x7f800000u) == 0x7f800000u && (bits & 0x007fffffu) != 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Single-precision add / subtract
// ---------------------------------------------------------------------------

TEST(SpuFloat, FloatingPointAddSub)
{
	SpuState st;
	st.r[10] = from_words(0x3FC00000, 0x40100000, 0xBF800000, 0x3F000000); // 1.5, 2.25, -1.0, 0.5
	st.r[11] = from_words(0x40000000, 0x3F800000, 0x40000000, 0x3F800000); // 2.0, 1.0, 2.0, 1.0

	run_inst(st, enc3(SpuOpcode::FA, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0x40600000, 0x40500000, 0x3F800000, 0x3FC00000));

	run_inst(st, enc3(SpuOpcode::FS, 13, 10, 11));
	EXPECT_EQ(st.r[13], from_words(0xBF000000, 0x3FA00000, 0xC0400000, 0xBF000000)); // -0.5, 1.25, -3.0, -0.5
}

// ---------------------------------------------------------------------------
// Single-precision multiply (RPCS3 denormal-flush semantics)
// ---------------------------------------------------------------------------

TEST(SpuFloat, FloatingPointMultiply)
{
	SpuState st;
	st.r[10] = from_words(0x3FC00000, 0x40100000, 0xBF800000, 0x3F000000); // 1.5, 2.25, -1.0, 0.5
	st.r[11] = from_words(0x40000000, 0x3F800000, 0x40000000, 0x3F800000); // 2.0, 1.0, 2.0, 1.0

	run_inst(st, enc3(SpuOpcode::FM, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0x40400000, 0x40100000, 0xC0000000, 0x3F000000));

	// Denormal operands flush to +0 (RPCS3 active path).
	run_inst(st, enc3(SpuOpcode::FM, 12, 13, 14)); // r13/r14 are cleared: 0 * 0
	EXPECT_EQ(st.r[12], from_words(0, 0, 0, 0));

	st.r[13] = VReg::from32r(0x00000001); // denormal min
	st.r[14] = VReg::from32r(0x40000000); // 2.0
	run_inst(st, enc3(SpuOpcode::FM, 12, 13, 14));
	EXPECT_EQ(st.r[12], VReg::from32r(0));

	// Extended results keep the xor-of-signs path.
	st.r[13] = VReg::from32r(0x7F800000); // +inf
	st.r[14] = VReg::from32r(0x3F800000); // 1.0
	run_inst(st, enc3(SpuOpcode::FM, 12, 13, 14));
	EXPECT_EQ(st.r[12], VReg::from32r(0x7F800000));

	// A zero operand counts as denormal for the flush.
	st.r[14] = VReg::from32r(0);
	run_inst(st, enc3(SpuOpcode::FM, 12, 13, 14));
	EXPECT_EQ(st.r[12], VReg::from32r(0));
}

// ---------------------------------------------------------------------------
// Fused multiply-accumulate forms (4-operand)
// ---------------------------------------------------------------------------

TEST(SpuFloat, FusedMultiplyAccumulate)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x40000000); // 2.0
	st.r[11] = VReg::from32r(0x40400000); // 3.0
	st.r[6] = VReg::from32r(0x3F000000);  // c = 0.5

	run_inst(st, enc4(SpuOpcode::FMA, 12, 10, 11, 6));
	EXPECT_EQ(st.r[12], VReg::from32r(0x40D00000)); // 6.5

	run_inst(st, enc4(SpuOpcode::FMS, 13, 10, 11, 6));
	EXPECT_EQ(st.r[13], VReg::from32r(0x40B00000)); // 5.5

	run_inst(st, enc4(SpuOpcode::FNMS, 14, 10, 11, 6));
	EXPECT_EQ(st.r[14], VReg::from32r(0xC0B00000)); // -5.5

	// Extended (exp==255) ra/rb are lowered to zero before the product.
	st.r[10] = VReg::from32r(0x7F800000); // +inf -> product 0
	run_inst(st, enc4(SpuOpcode::FMA, 15, 10, 11, 6));
	EXPECT_EQ(st.r[15], VReg::from32r(0x3F000000)); // 0 * 3.0 + 0.5
}

// ---------------------------------------------------------------------------
// Floating-point compares
// ---------------------------------------------------------------------------

TEST(SpuFloat, FloatingPointCompare)
{
	// FCGT: final_b < final_a; extended operands lowered, denormals flushed.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0x40400000); // 3.0
		st.r[11] = VReg::from32r(0x40000000); // 2.0
		run_inst(st, enc3(SpuOpcode::FCGT, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

		st.r[10] = VReg::from32r(0x40000000);
		st.r[11] = VReg::from32r(0x40400000);
		run_inst(st, enc3(SpuOpcode::FCGT, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0));

		// Extended +inf lowers to 0x7F000000 (2^127); 0.5 still loses.
		st.r[10] = VReg::from32r(0x7F800000);
		st.r[11] = VReg::from32r(0x3F000000);
		run_inst(st, enc3(SpuOpcode::FCGT, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

		// Extended b with a larger lowered magnitude loses.
		st.r[10] = VReg::from32r(0x7F800000); // -> 0x7F000000
		st.r[11] = VReg::from32r(0x7FFFFFFF); // -> 0x7F7FFFFF
		run_inst(st, enc3(SpuOpcode::FCGT, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0));
	}
	// FCMGT: magnitude compare.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0xC0400000); // -3.0
		st.r[11] = VReg::from32r(0x40000000); // 2.0
		run_inst(st, enc3(SpuOpcode::FCMGT, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

		st.r[10] = VReg::from32r(0x3F000000); // 0.5
		st.r[11] = VReg::from32r(0x3F800000); // 1.0
		run_inst(st, enc3(SpuOpcode::FCMGT, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0));
	}
	// FCEQ: IEEE equality.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0x40000000); // 2.0
		st.r[11] = VReg::from32r(0x40000000);
		run_inst(st, enc3(SpuOpcode::FCEQ, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

		st.r[10] = VReg::from32r(0);       // +0.0
		st.r[11] = VReg::from32r(0x80000000); // -0.0
		run_inst(st, enc3(SpuOpcode::FCEQ, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

		st.r[10] = VReg::from32r(0x7FC00000); // NaN
		st.r[11] = VReg::from32r(0x7FC00000);
		run_inst(st, enc3(SpuOpcode::FCEQ, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0));
	}
	// FCMEQ: sign-insensitive equality.
	{
		SpuState st;
		st.r[10] = VReg::from32r(0xC0000000); // -2.0
		st.r[11] = VReg::from32r(0x40000000); // +2.0
		run_inst(st, enc3(SpuOpcode::FCMEQ, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));

		st.r[10] = VReg::from32r(0x7FC00000); // NaN
		st.r[11] = VReg::from32r(0x7FC00000);
		run_inst(st, enc3(SpuOpcode::FCMEQ, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0));
	}
}

// ---------------------------------------------------------------------------
// Estimate instructions (LUT lookups, values locked to RPCS3 tables)
// ---------------------------------------------------------------------------

TEST(SpuFloat, Estimates)
{
	{
		SpuState st;
		st.r[10] = from_words(0x3F800000, 0x40000000, 0x3F000000, 0x40800000); // 1.0, 2.0, 0.5, 4.0
		run_inst(st, enc3(SpuOpcode::FREST, 12, 10, 11));
		EXPECT_EQ(st.r[12], from_words(0x3F7FFBE0, 0x3EFFFBE0, 0x3FFFFBE0, 0x3E7FFBE0));

		// Sign bit is preserved for negative inputs.
		st.r[10] = VReg::from32r(0xBF800000); // -1.0
		run_inst(st, enc3(SpuOpcode::FREST, 12, 10, 11));
		EXPECT_EQ(st.r[12], VReg::from32r(0xBF7FFBE0));
	}
	{
		SpuState st;
		st.r[10] = from_words(0x3F800000, 0x40800000, 0x40000000, 0x3F000000); // 1.0, 4.0, 2.0, 0.5
		run_inst(st, enc3(SpuOpcode::FRSQEST, 12, 10, 11));
		EXPECT_EQ(st.r[12], from_words(0x3F7FFDF4, 0x3EFFFDF4, 0x3F350160, 0x3FB50160));
	}
}

// ---------------------------------------------------------------------------
// FI: reciprocal refine table
// ---------------------------------------------------------------------------

TEST(SpuFloat, ReciprocalRefine)
{
	// b = 0x3F820200 (base 1.015625, step fraction 0x200 = 0.0625),
	// a mantissa 0x10000 -> y = 0.125.
	// frac = 1.015625 - 0.0625 * 0.125 = 1.0078125 (0x3F810000).
	SpuState st;
	st.r[10] = VReg::from32r(0x00010000);
	st.r[11] = VReg::from32r(0x3F820200);
	run_inst(st, enc3(SpuOpcode::FI, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x3F810000));

	// y = 0 keeps the base value.
	st.r[10] = VReg::from32r(0);
	run_inst(st, enc3(SpuOpcode::FI, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from32r(0x3F820000));
}

// ---------------------------------------------------------------------------
// Floating <-> integer conversions
// ---------------------------------------------------------------------------

TEST(SpuFloat, FloatToInteger)
{
	// CFLTS: trunc(ra * 2^18) with i8 = 0.
	SpuState st;
	st.r[10] = from_words(0x3F800000, 0xBFC00000, 0x00000000, 0x7FC00000); // 1.0, -1.5, 0.0, NaN
	run_inst(st, enc_rri(SpuOpcode::CFLTS, 12, 10, 0, 8));
	EXPECT_EQ(st.r[12], from_words(0x00040000, 0xFFFA0000, 0, 0x80000000)); // NaN -> INT_MIN

	// Values at or beyond 2^31 complement the clamped result.
	st.r[10] = VReg::from32r(0x46800000); // 16384.0 -> 16384 * 2^18 = 2^32
	run_inst(st, enc_rri(SpuOpcode::CFLTS, 12, 10, 0, 8));
	EXPECT_EQ(st.r[12], VReg::from32r(0x80000000));

	// CFLTU: unsigned; negatives -> 0, values >= 2^32 saturate.
	st.r[10] = from_words(0x40600000, 0xC0000000, 0x00000000, 0x3F000000); // 3.5, -2.0, 0.0, 0.5
	run_inst(st, enc_rri(SpuOpcode::CFLTU, 12, 10, 0, 8));
	EXPECT_EQ(st.r[12], from_words(0x000E0000, 0, 0, 0x00020000)); // 3.5*2^18, 0, 0, 0.5*2^18

	st.r[10] = VReg::from32r(0x48435000); // 200000.0 -> 52.4e9 >= 2^32
	run_inst(st, enc_rri(SpuOpcode::CFLTU, 12, 10, 0, 8));
	EXPECT_EQ(st.r[12], VReg::from32r(0xFFFFFFFF));
}

TEST(SpuFloat, IntegerToFloat)
{
	// CSFLT: (s32 ra) * 2^0 with i8 = 155.
	SpuState st;
	st.r[10] = from_words(0x00000005, 0xFFFFFFFE, 0x00000000, 0x0000007F); // 5, -2, 0, 127
	run_inst(st, enc_rri(SpuOpcode::CSFLT, 12, 10, 155, 8));
	EXPECT_EQ(st.r[12], from_words(0x40A00000, 0xC0000000, 0, 0x42FE0000));

	// Scaling: i8 = 141 -> factor 2^-14; 2 -> 2^-13, -4 -> -2^-12.
	st.r[10] = from_words(0x00000002, 0xFFFFFFFC, 0, 0);
	run_inst(st, enc_rri(SpuOpcode::CSFLT, 12, 10, 141, 8));
	EXPECT_EQ(st.r[12], from_words(0x39000000, 0xB9800000, 0, 0));

	// CUFLT: unsigned 32-bit input (sign bit ignored in the RPCS3 path).
	st.r[10] = from_words(0x00010000, 0x00000003, 0x00000000, 0x00000000); // 65536, 3, 0, 0
	run_inst(st, enc_rri(SpuOpcode::CUFLT, 12, 10, 155, 8));
	EXPECT_EQ(st.r[12], from_words(0x47800000, 0x40400000, 0, 0));
}

// ---------------------------------------------------------------------------
// Double-precision arithmetic
// ---------------------------------------------------------------------------

TEST(SpuFloat, DoublePrecisionArithmetic)
{
	// DFA / DFS are pure doubleword add/sub.
	SpuState st;
	st.r[10] = VReg::from64(0x3FF0000000000000ull, 0xBFE0000000000000ull); // 1.0, -0.5
	st.r[11] = VReg::from64(0x4000000000000000ull, 0x3FE0000000000000ull); // 2.0, 0.5
	run_inst(st, enc3(SpuOpcode::DFA, 12, 10, 11));
	EXPECT_EQ(st.r[12], VReg::from64(0x4008000000000000ull, 0x0000000000000000ull)); // 3.0, -0.0

	run_inst(st, enc3(SpuOpcode::DFS, 13, 10, 11));
	EXPECT_EQ(st.r[13], VReg::from64(0xBFF0000000000000ull, 0xBFF0000000000000ull)); // -1.0, -1.0

	// DFM.
	st.r[10] = VReg::from64(0x3FF8000000000000ull, 0x3FE0000000000000ull); // 1.5, 0.5
	st.r[11] = VReg::from64(0x4000000000000000ull, 0xC010000000000000ull); // 2.0, -4.0
	run_inst(st, enc3(SpuOpcode::DFM, 14, 10, 11));
	EXPECT_EQ(st.r[14], VReg::from64(0x4008000000000000ull, 0xC000000000000000ull)); // 3.0, -2.0

	// DFMA/DFMS/DFNMA/DFNMS accumulate into the op.rt register (RPCS3 active
	// semantics; 2.0*3.0 + 0.5 with c = r6).
	st.r[10] = VReg::from64(0x4000000000000000ull, 0); // 2.0
	st.r[11] = VReg::from64(0x4008000000000000ull, 0); // 3.0
	st.r[6] = VReg::from64(0x3FE0000000000000ull, 0);  // c = 0.5
	run_inst(st, enc3(SpuOpcode::DFMA, 6, 10, 11));
	EXPECT_EQ(st.r[6], VReg::from64(0x401A000000000000ull, 0)); // 6.5

	st.r[6] = VReg::from64(0x3FE0000000000000ull, 0);
	run_inst(st, enc3(SpuOpcode::DFMS, 6, 10, 11));
	EXPECT_EQ(st.r[6], VReg::from64(0x4016000000000000ull, 0)); // 5.5

	st.r[6] = VReg::from64(0x3FE0000000000000ull, 0);
	run_inst(st, enc3(SpuOpcode::DFNMA, 6, 10, 11));
	EXPECT_EQ(st.r[6], VReg::from64(0xC01A000000000000ull, 0x8000000000000000ull)); // -6.5, -0.0

	st.r[6] = VReg::from64(0x3FE0000000000000ull, 0);
	run_inst(st, enc3(SpuOpcode::DFNMS, 6, 10, 11));
	EXPECT_EQ(st.r[6], VReg::from64(0xC016000000000000ull, 0)); // -5.5
}

// ---------------------------------------------------------------------------
// Single/double widening and narrowing
// ---------------------------------------------------------------------------

TEST(SpuFloat, WidenAndNarrow)
{
	SpuState st;
	st.r[10] = from_words(0, 0x3F800000, 0, 0x40000000); // word1 = 1.0f, word3 = 2.0f
	run_inst(st, enc3(SpuOpcode::FESD, 11, 10, 11));
	EXPECT_EQ(st.r[11], VReg::from64(0x3FF0000000000000ull, 0x4000000000000000ull));

	st.r[10] = VReg::from64(0x3FF0000000000000ull, 0xC000000000000000ull); // 1.0, -2.0
	run_inst(st, enc3(SpuOpcode::FRDS, 12, 10, 11));
	EXPECT_EQ(st.r[12], from_words(0, 0x3F800000, 0, 0xC0000000));
}

TEST(SpuFloat, FscrReadWrite)
{
	SpuState st;
	st.r[10] = VReg::from32r(0x12345678);

	// FSCRWR drops the value (no FPSCR state yet).
	run_inst(st, enc3(SpuOpcode::FSCRWR, 10, 0, 0));
	// FSCRRD clears the destination.
	run_inst(st, enc3(SpuOpcode::FSCRRD, 12, 0, 0));
	EXPECT_EQ(st.r[12], VReg{});
}

TEST(SpuFloat, SpecialValueArithmetic)
{
	SpuState st;
	st.r[10] = from_words(kF32PosZeroBits, kF32NegZeroBits, kF32NegInfBits, kF32QNaNBits);
	st.r[11] = from_words(kF32NegZeroBits, kF32NegZeroBits, kF32OneBits, kF32OneBits);

	run_inst(st, enc3(SpuOpcode::FA, 12, 10, 11));
	EXPECT_EQ(st.r[12].u32(0), kF32PosZeroBits);
	EXPECT_EQ(st.r[12].u32(1), kF32NegZeroBits);
	EXPECT_EQ(st.r[12].u32(2), kF32NegInfBits);
	EXPECT_TRUE(is_nan_word(st.r[12].u32(3)));

	run_inst(st, enc3(SpuOpcode::FS, 13, 10, 11));
	EXPECT_EQ(st.r[13].u32(0), kF32PosZeroBits);
	EXPECT_EQ(st.r[13].u32(1), kF32PosZeroBits);
	EXPECT_EQ(st.r[13].u32(2), kF32NegInfBits);
	EXPECT_TRUE(is_nan_word(st.r[13].u32(3)));

	st.r[10] = from_words(kF32PosZeroBits, kF32OneBits, kF32NegInfBits, kF32QNaNBits);
	st.r[11] = from_words(kF32NegOneBits, kF32NegZeroBits, kF32OneBits, kF32OneBits);
	run_inst(st, enc3(SpuOpcode::FM, 14, 10, 11));
	EXPECT_EQ(st.r[14].u32(0), kF32PosZeroBits);
	EXPECT_EQ(st.r[14].u32(1), kF32PosZeroBits);
	EXPECT_EQ(st.r[14].u32(2), kF32NegInfBits);
	EXPECT_TRUE(is_nan_word(st.r[14].u32(3)));

	st.r[10] = VReg::from32r(kF32OneBits);
	st.r[11] = VReg::from32r(kF32OneBits);
	st.r[6] = from_words(kF32NegZeroBits, kF32PosInfBits, kF32NegInfBits, kF32QNaNBits);
	run_inst(st, enc4(SpuOpcode::FMA, 15, 10, 11, 6));
	EXPECT_EQ(st.r[15].u32(0), kF32OneBits);
	EXPECT_EQ(st.r[15].u32(1), kF32PosInfBits);
	EXPECT_EQ(st.r[15].u32(2), kF32NegInfBits);
	EXPECT_TRUE(is_nan_word(st.r[15].u32(3)));
}

TEST(SpuFloat, ConversionAndWidenNarrowEdges)
{
	SpuState st;
	st.r[10] = from_words(kF32PosInfBits, kF32NegInfBits, kF32QNaNBits, kF32NegZeroBits);

	run_inst(st, enc_rri(SpuOpcode::CFLTS, 12, 10, 155, 8));
	EXPECT_EQ(st.r[12], from_words(0x80000000u, 0x80000000u, 0x80000000u, 0));

	run_inst(st, enc_rri(SpuOpcode::CFLTU, 13, 10, 155, 8));
	EXPECT_EQ(st.r[13], from_words(0xffffffffu, 0, 0, 0));

	st.r[10] = from_words(0, kF32PosInfBits, 0, kF32NegZeroBits);
	run_inst(st, enc3(SpuOpcode::FESD, 11, 10, 11));
	EXPECT_EQ(st.r[11], VReg::from64(0x7ff0000000000000ull, 0x8000000000000000ull));

	st.r[10] = VReg::from64(0x7ff8000000000000ull, 0xfff0000000000000ull);
	run_inst(st, enc3(SpuOpcode::FRDS, 12, 10, 11));
	EXPECT_EQ(st.r[12].u32(0), 0u);
	EXPECT_TRUE(is_nan_word(st.r[12].u32(1)));
	EXPECT_EQ(st.r[12].u32(2), 0u);
	EXPECT_EQ(st.r[12].u32(3), kF32NegInfBits);
}
