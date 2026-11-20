#include <cstdint>

#include <gtest/gtest.h>

#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

constexpr u64 U64 = 0xFFFFFFFFFFFFFFFFull;
constexpr u64 U32 = 0x00000000FFFFFFFFull;

// CR0 field access: bits 0b LT GT EQ SO
inline u32 cr0(const PpuState& s)
{
	return s.cr_field(0);
}

inline u32 crf(const PpuState& s, u32 n)
{
	return s.cr_field(n);
}

} // namespace

// ---------------------------------------------------------------------------
// Immediate arithmetic (ADDI / ADDIS / MULLI / ADDIC / SUBFIC)
// ---------------------------------------------------------------------------

TEST(PpuArithmetic, AddiAddis)
{
	MemorySpace mem;
	PpuState s{mem};

	// addi r3, r4, 5
	s.gpr[4] = 0x10;
	auto r = run_inst(s, d_form(0x0e, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x15);

	// addi r3, r4, -5 (sign-extended immediate)
	s.gpr[4] = 0;
	r = run_inst(s, d_form(0x0e, 3, 4, static_cast<u32>(-5)));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64 - 4);

	// addi with rA == 0 is the immediate-only form (gpr[0] ignored).
	s.gpr[0] = 0xdeadbeef'cafebabe;
	r = run_inst(s, d_form(0x0e, 6, 0, 7));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[6], 7);

	// addis r3, r4, -1: imm = sign-extended(i) << 16
	s.gpr[4] = 1;
	r = run_inst(s, d_form(0x0f, 3, 4, static_cast<u32>(-1)));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xFFFFFFFFFFFF0001ull);

	// addis r3, r0, 0x7fff (rA==0 -> just the shifted immediate)
	r = run_inst(s, d_form(0x0f, 3, 0, 0x7fff));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x7fff0000ull);
}

TEST(PpuArithmetic, AddicCarry)
{
	MemorySpace mem;
	PpuState s{mem};

	// addic r3, r4, 5 (no carry)
	s.gpr[4] = 1;
	auto r = run_inst(s, d_form(0x0c, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 6);
	EXPECT_FALSE(s.xer_ca());

	// addic. r4, r4, -1 (Rc, negative result, no carry out, CR0 LT)
	s.gpr[4] = 0;
	r = run_inst(s, d_form(0x0d, 4, 4, static_cast<u32>(-1)));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], U64);
	EXPECT_FALSE(s.xer_ca());
	EXPECT_EQ(cr0(s), 0b1000);

	// addic. : -1 + 1 = 0 -> carry out, CR0 EQ
	s.gpr[4] = U64;
	r = run_inst(s, d_form(0x0d, 4, 4, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], 0);
	EXPECT_TRUE(s.xer_ca());
	EXPECT_EQ(cr0(s), 0b0010);

	// addic. : 5 + 0x0fff (no carry)
	s.gpr[4] = 5;
	r = run_inst(s, d_form(0x0d, 4, 4, 0x0fff));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], 0x1004);
	EXPECT_FALSE(s.xer_ca());
	EXPECT_EQ(cr0(s), 0b0100);
}

TEST(PpuArithmetic, AddicDoesNotSetCr)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[4] = 0x05e00080;
	s.cr_saturate_field(0, false, false, true, false);
	auto r = run_inst(s, d_form(0x0c, 5, 4, 0x197f));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[5], 0x05e019ff);
	EXPECT_EQ(cr0(s), 0b0010);
}

TEST(PpuArithmetic, Subfic)
{
	MemorySpace mem;
	PpuState s{mem};

	// subfic r3, r4, 10 : r3 = 10 - r4
	s.gpr[4] = 3;
	auto r = run_inst(s, d_form(0x08, 3, 4, 10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 7);

	// 10 - 16 = -6
	s.gpr[4] = 0x10;
	r = run_inst(s, d_form(0x08, 3, 4, 10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64 - 5);
}

TEST(PpuArithmetic, Mulli)
{
	MemorySpace mem;
	PpuState s{mem};
	s.gpr[4] = 1000;
	auto r = run_inst(s, d_form(0x07, 3, 4, 30));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 30000);
}

// ---------------------------------------------------------------------------
// X-form add / subtract with OV and Rc
// ---------------------------------------------------------------------------

TEST(PpuArithmetic, AddSubtract)
{
	MemorySpace mem;
	PpuState s{mem};

	// add r3, r4, r5
	s.gpr[4] = 0x100;
	s.gpr[5] = 0x200;
	auto r = run_inst(s, x_form(0x10a, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x300);

	// add. r3, r4, r5 -> EQ
	s.gpr[4] = U64;
	s.gpr[5] = 1;
	r = run_inst(s, x_form(0x10a, 3, 4, 5, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_EQ(cr0(s), 0b0010);

	// addo. overflows, XER OV+SO set, CR0 gets LT+SO
	s.gpr[4] = 0x7FFFFFFFFFFFFFFFull;
	s.gpr[5] = 1;
	r = run_inst(s, x_form(0x30a, 3, 4, 5, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x8000000000000000ull);
	EXPECT_TRUE(s.xer_ov());
	EXPECT_TRUE(s.xer_so());
	EXPECT_EQ(cr0(s), 0b1001); // LT | SO

	// subf r3, r4, r5  : r5 - r4
	s.gpr[4] = 20;
	s.gpr[5] = 7;
	r = run_inst(s, x_form(0x028, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64 - 12); // -13

	// subfc r3, r4, r5 (r5 - r4, sets CA on no-borrow: r5 >= r4)
	s.gpr[4] = 1;
	s.gpr[5] = 5;
	r = run_inst(s, x_form(0x008, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 4);
	EXPECT_TRUE(s.xer_ca());

	// addc r3, r4, r5 (carry out on wrap)
	s.gpr[4] = U64;
	s.gpr[5] = 1;
	r = run_inst(s, x_form(0x00a, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_TRUE(s.xer_ca());

	// subfe r3, r4, r5 : ~r4 + r5 + CA; CA from previous is 1 -> r5 - r4
	s.gpr[4] = 5;
	s.gpr[5] = 20;
	r = run_inst(s, x_form(0x088, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 15);
	EXPECT_TRUE(s.xer_ca());
}

TEST(PpuArithmetic, AddeAddmeAddzeWithCarry)
{
	MemorySpace mem;
	PpuState s{mem};

	// adde r3, r4, r5 with CA=1
	s.xer_set_ca(true);
	s.gpr[4] = 1;
	s.gpr[5] = 2;
	auto r = run_inst(s, x_form(0x08a, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 4);
	EXPECT_FALSE(s.xer_ca());

	// addze r3, r4 with CA=1 (+1)
	s.xer_set_ca(true);
	s.gpr[4] = 0x10;
	r = run_inst(s, x_form(0x0ca, 3, 4, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x11);

	// addme r3, r4 (adds -1) with CA=0
	s.xer_set_ca(false);
	s.gpr[4] = 5;
	r = run_inst(s, x_form(0x0ea, 3, 4, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 4);

	// addme with CA=1 wraps: 0 + (-1) + 1 = 0, CA set
	s.xer_set_ca(true);
	s.gpr[4] = 0;
	r = run_inst(s, x_form(0x0ea, 3, 4, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_TRUE(s.xer_ca());
}

TEST(PpuArithmetic, Neg)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[4] = 5;
	auto r = run_inst(s, x_form(0x068, 3, 4, 0)); // NEG r3, r4 (source in rA)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64 - 4);

	// neg of INT64_MIN stays INT64_MIN; NEGO sets no OV here
	s.gpr[4] = 0x8000000000000000ull;
	r = run_inst(s, x_form(0x268, 3, 4, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x8000000000000000ull);
	EXPECT_FALSE(s.xer_ov());
}

// ---------------------------------------------------------------------------
// Multiply / divide
// ---------------------------------------------------------------------------

TEST(PpuArithmetic, Multiply)
{
	MemorySpace mem;
	PpuState s{mem};

	// mulhdu r3, r4, r5: (1<<62) * 4 = 1<<64 -> high is 1
	s.gpr[4] = 0x4000000000000000ull;
	s.gpr[5] = 4;
	auto r = run_inst(s, x_form(0x009, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1);

	// mulhd r3, r4, r5: 4 * 8 = 32 -> high is 0
	s.gpr[4] = 4;
	s.gpr[5] = 8;
	r = run_inst(s, x_form(0x049, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);

	// mulhw r3, r4, r5 uses only the low 32 bits: 0x40000000 * 4 -> 1
	s.gpr[4] = 0xdeadbeef40000000ull;
	s.gpr[5] = 4;
	r = run_inst(s, x_form(0x04b, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1);

	// mulhw of -1 * 2 -> 0xFFFFFFFF, zero-extended into the doubleword
	s.gpr[4] = 0xffffffffull;
	s.gpr[5] = 2;
	r = run_inst(s, x_form(0x04b, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xffffffffull);

	// mulhwu of 0xFFFFFFFF * 2 -> 0x1FFFFFFFE -> high 1
	s.gpr[4] = 0x1ffffffffull;
	s.gpr[5] = 2;
	r = run_inst(s, x_form(0x00b, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1);

	// mullw r3, r4, r5 (32-bit operands): 3 * 2
	s.gpr[4] = 0xdeadbeef00000003ull;
	s.gpr[5] = 2;
	r = run_inst(s, x_form(0x0eb, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 6);

	// mullwo: 0x80000000 * 2 as s32 -> 0xFFFFFFFF00000000, OV set
	s.gpr[4] = 0xdeadbeef80000000ull;
	s.gpr[5] = 2;
	r = run_inst(s, x_form(0x0eb, 3, 4, 5, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xFFFFFFFF00000000ull);
	EXPECT_TRUE(s.xer_ov());
	EXPECT_EQ(cr0(s), 0b1001); // LT | SO
}

TEST(PpuArithmetic, MulldOe)
{
	MemorySpace mem;
	PpuState s{mem};

	// mulld r3, r4, r5: 0x1000000000000000 * 0x10 = 1<<68 -> low bits 0
	s.gpr[4] = 0x1000000000000000ull;
	s.gpr[5] = 0x10;
	auto r = run_inst(s, x_form(0x0e9, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);

	// mulldo. overflow: INT64_MIN * 2 -> OV + SO, CR0 from result (=0)
	s.gpr[4] = 0x8000000000000000ull;
	s.gpr[5] = 2;
	r = run_inst(s, x_form(0x0e9, 3, 4, 5, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(s.xer_ov());
	EXPECT_TRUE(s.xer_so());
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_EQ(cr0(s), 0b0011); // EQ | SO
}

TEST(PpuArithmetic, Divide)
{
	MemorySpace mem;
	PpuState s{mem};

	// divw r3, r4, r5: -1 / -1 = 1 (no overflow)
	s.gpr[4] = U64;
	s.gpr[5] = U64;
	auto r = run_inst(s, x_form(0x1eb, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1);
	EXPECT_FALSE(s.xer_ov());

	// divwo. INT32_MIN / -1 -> 0, OV + SO, CR0 EQ | SO
	s.gpr[4] = 0x0000000080000000ull;
	s.gpr[5] = U64;
	r = run_inst(s, x_form(0x1eb, 3, 4, 5, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_TRUE(s.xer_ov());
	EXPECT_TRUE(s.xer_so());
	EXPECT_EQ(cr0(s), 0b0011);

	// divwo. by zero -> 0, OV
	s.gpr[4] = 42;
	s.gpr[5] = 0;
	r = run_inst(s, x_form(0x1eb, 3, 4, 5, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_TRUE(s.xer_ov());

	// divwu: 0xFFFFFFF0 / 0x10
	s.gpr[4] = 0xFFFFFFF0ull;
	s.gpr[5] = 0x10;
	r = run_inst(s, x_form(0x1cb, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0FFFFFFFull);

	// divdu: 0xFFFFFFFFFFFFFFFF / 2
	s.gpr[4] = U64;
	s.gpr[5] = 2;
	r = run_inst(s, x_form(0x1c9, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x7FFFFFFFFFFFFFFFull);

	// divd: 10 / 3 = 3 (signed 64)
	s.gpr[4] = 10;
	s.gpr[5] = 3;
	r = run_inst(s, x_form(0x1e9, 3, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 3);

	// divdo INT64_MIN / -1 -> 0, OV
	s.gpr[4] = 0x8000000000000000ull;
	s.gpr[5] = U64;
	r = run_inst(s, x_form(0x1e9, 3, 4, 5, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_TRUE(s.xer_ov());
}

// ---------------------------------------------------------------------------
// Logical / shift / rotate / extend / count
// ---------------------------------------------------------------------------

TEST(PpuArithmetic, DFormLogical)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[3] = 0xAAAAAAAAAAAAAAAAull;
	auto r = run_inst(s, d_form(0x18, 3, 3, 0x00FF)); // ori
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xAAAAAAAAAAAAAAFFull);

	EXPECT_TRUE(executed_ok(run_inst(s, d_form(0x19, 3, 3, 0x00FF)))); // oris
	EXPECT_EQ(s.gpr[3], 0xAAAAAAAAAAFFAAFFull);

	EXPECT_TRUE(executed_ok(run_inst(s, d_form(0x1a, 3, 3, 0xFF00)))); // xori
	EXPECT_EQ(s.gpr[3], 0xAAAAAAAAAAFF55FFull);

	EXPECT_TRUE(executed_ok(run_inst(s, d_form(0x1b, 3, 3, 0x00FF)))); // xoris
	EXPECT_EQ(s.gpr[3], 0xAAAAAAAAAA0055FFull);

	// andi. r3, r4, 0x00F0 sets CR0 (rS=r4, rA=r3)
	s.gpr[4] = 0x1111111111111111ull;
	EXPECT_TRUE(executed_ok(run_inst(s, d_form(0x1c, 4, 3, 0x00F0))));
	EXPECT_EQ(s.gpr[3], 0x10);
	EXPECT_EQ(cr0(s), 0b0100); // GT (positive nonzero)

	// andis. r3, r4, 0x00FF with zero source -> EQ
	s.gpr[4] = 0;
	EXPECT_TRUE(executed_ok(run_inst(s, d_form(0x1d, 4, 3, 0x00FF))));
	EXPECT_EQ(s.gpr[3], 0);
	EXPECT_EQ(cr0(s), 0b0010);
}

TEST(PpuArithmetic, XFormLogical)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[4] = 0x0F0F0F0F'0F0F0F0Full;
	s.gpr[5] = 0x00FF00FF'00FF00FFull;

	auto r = run_inst(s, x_form(0x01c, 4, 3, 5)); // and r3, r4, r5 (dest rA, src rS/rB)
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x000F000F'000F000Full);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x1bc, 4, 3, 5)))); // or
	EXPECT_EQ(s.gpr[3], 0x0FFF0FFF'0FFF0FFFull);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x13c, 4, 3, 5)))); // xor
	EXPECT_EQ(s.gpr[3], 0x0FF00FF0'0FF00FF0ull);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x03c, 4, 3, 5)))); // andc
	EXPECT_EQ(s.gpr[3], 0x0F000F00'0F000F00ull);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x19c, 4, 3, 5)))); // orc
	EXPECT_EQ(s.gpr[3], 0xFF0FFF0F'FF0FFF0Full);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x1dc, 4, 3, 5)))); // nand
	EXPECT_EQ(s.gpr[3], 0xFFF0FFF0'FFF0FFF0ull);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x07c, 4, 3, 5)))); // nor
	EXPECT_EQ(s.gpr[3], 0xF000F000'F000F000ull);

	EXPECT_TRUE(executed_ok(run_inst(s, x_form(0x11c, 4, 3, 5, false, true)))); // eqv. (Rc)
	EXPECT_EQ(s.gpr[3], 0xF00FF00F'F00FF00Full);
	EXPECT_EQ(cr0(s), 0b1000); // negative
}

TEST(PpuArithmetic, Shifts)
{
	MemorySpace mem;
	PpuState s{mem};

	// slw r3, r4, r5 (dest in rA field, source in rt)
	s.gpr[4] = 0x8000000080000001ull;
	s.gpr[5] = 3;
	auto r = run_inst(s, x_form(0x018, 4, 3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000000000000008ull);

	// srw r3, r4, r5
	s.gpr[4] = 0x8000000080000001ull;
	s.gpr[5] = 3;
	r = run_inst(s, x_form(0x218, 4, 3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000000010000000ull);

	// sld r3, r4, r5 (64-bit)
	s.gpr[4] = 1;
	s.gpr[5] = 40;
	r = run_inst(s, x_form(0x01b, 4, 3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1ull << 40);

	// srd r3, r4, r5 : 2^63 >> 40 = 2^23
	s.gpr[4] = 0x8000000000000000ull;
	s.gpr[5] = 40;
	r = run_inst(s, x_form(0x21b, 4, 3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000000000800000ull);

	// srad r3, r4, r5 : -1 >> 3 = -1, CA set (non-zero bits shifted out)
	s.gpr[4] = U64;
	s.gpr[5] = 3;
	r = run_inst(s, x_form(0x31a, 4, 3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64);
	EXPECT_TRUE(s.xer_ca());

	// srad r3, r4, r5 : -8 >> 3 = -1 exactly, CA clear
	s.gpr[4] = 0xFFFFFFFFFFFFFFF8ull;
	s.gpr[5] = 3;
	r = run_inst(s, x_form(0x31a, 4, 3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64);
	EXPECT_FALSE(s.xer_ca());

	// srawi r3, r4, 6 (X-form: the SH field sits in the rb slot)
	s.gpr[4] = 0x10000;
	r = run_inst(s, x_form(0x338, 4, 3, 6));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x400ull);
	EXPECT_FALSE(s.xer_ca());

	// srawi r4, r4, 3 (rd == rs): -8 >> 3 = -1 exactly, CA clear
	s.gpr[4] = 0xFFFFFFFFFFFFFFF8ull;
	r = run_inst(s, x_form(0x338, 4, 4, 3));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], U64);
	EXPECT_FALSE(s.xer_ca());

	// srawi r3, r4, 1: -1 >> 1 = -1, CA set (non-zero bits shifted out)
	s.gpr[4] = U64;
	r = run_inst(s, x_form(0x338, 4, 3, 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], U64);
	EXPECT_TRUE(s.xer_ca());

	// sradi r3, r4, 40 (XS-form: SH bit 5 lives in bit 30 of the word)
	s.gpr[4] = 1ull << 62;
	r = run_inst(s,
	             (31u << 26) | (4u << 21) | (3u << 16) | ((40 & 0x1f) << 11) |
	                 (0x19du << 2) | (((40 >> 5) & 1) << 1));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1ull << 22);
	EXPECT_FALSE(s.xer_ca());
}

TEST(PpuArithmetic, ExtendAndCount)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[4] = 0x80;
	auto r = run_inst(s, x_form(0x3ba, 4, 3, 0)); // extsb r3, r4
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xFFFFFFFFFFFFFF80ull);

	s.gpr[4] = 0x8000;
	r = run_inst(s, x_form(0x39a, 4, 3, 0)); // extsh r3, r4
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xFFFFFFFFFFFF8000ull);

	s.gpr[4] = 0x80000000;
	r = run_inst(s, x_form(0x3da, 4, 3, 0)); // extsw r3, r4
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xFFFFFFFF80000000ull);

	s.gpr[4] = 0;
	r = run_inst(s, x_form(0x01a, 4, 3, 0)); // cntlzw r3, r4
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 32);

	s.gpr[4] = 0x80000000ull;
	r = run_inst(s, x_form(0x01a, 4, 3, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);

	s.gpr[4] = 1ull << 40;
	r = run_inst(s, x_form(0x03a, 4, 3, 0)); // cntlzd r3, r4
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 23);
}

TEST(PpuArithmetic, RotateMask)
{
	MemorySpace mem;
	PpuState s{mem};

	// rlwinm r3, r4, 5, 0, 31: default 32-bit mask keeps the whole rotated word
	s.gpr[4] = 0x0000000000000001ull;
	auto r = run_inst(s, m_form(0x15, 4, 3, 5, 0, 31));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000000000000020ull);

	// rlwinm r3, r4, 0, 31, 31: mask keeps only bit 31 (LSB of the word); result 1
	s.gpr[4] = 0x8000000000000001ull;
	r = run_inst(s, m_form(0x15, 4, 3, 0, 31, 31));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 1);

	// rlwnm r3, r4, r5, 31, 31 with r5 = 1: rotl32(1, 1) = 2, masked bit 31 is 0
	s.gpr[4] = 0x8000000000000001ull;
	s.gpr[5] = 1;
	r = run_inst(s, m_form(0x17, 4, 3, 5, 31, 31));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);
}

// ---------------------------------------------------------------------------
// Compare
// ---------------------------------------------------------------------------

TEST(PpuArithmetic, Compare)
{
	MemorySpace mem;
	PpuState s{mem};

	// cmp cr0, r4, r5 (signed 32)
	s.gpr[4] = 0xFFFFFFFF00000010ull;
	s.gpr[5] = 1;
	auto r = run_inst(s, x_form_cmp(0x000, 0, false, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(cr0(s), 0b0100); // GT

	// cmp with L=1 (64-bit): -1 is negative even when its low word looks positive
	s.gpr[4] = U64;
	s.gpr[5] = 0;
	r = run_inst(s, x_form_cmp(0x000, 0, true, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(cr0(s), 0b1000); // LT

	// cmpl cr5 (unsigned 64): U64 > 1
	r = run_inst(s, x_form_cmp(0x020, 5, true, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(crf(s, 5), 0b0100);

	// cmpi r4, imm : 0x10 == 0x10 -> EQ
	s.gpr[4] = 0x10;
	r = run_inst(s, d_form_cmp(0x0b, 0, false, 4, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(cr0(s), 0b0010);

	// cmpli r4, imm : 0x10 < 0xFF -> LT
	r = run_inst(s, d_form_cmp(0x0a, 0, false, 4, 0xFF));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(cr0(s), 0b1000);
}