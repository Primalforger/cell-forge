#include <cstdint>

#include <gtest/gtest.h>

#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

// Helpers to model the interpreter's BO decoding (per ISA branch-taken logic).
constexpr u32 BO_ALWAYS = 0x14; // 0b10100
constexpr u32 BO_BT     = 0x0c; // 0b01100 branch if cr[bi] true
constexpr u32 BO_BF     = 0x04; // 0b00100 branch if cr[bi] false
constexpr u32 BO_BDNZ   = 0x10; // 0b10000 decrement, branch if ctr != 0
constexpr u32 BO_BDZ    = 0x12; // 0b10010 decrement, branch if ctr == 0
constexpr u32 BO_BDNZT  = 0x08; // 0b01000 decrement, branch if ctr != 0 && cr[bi]

inline u32 cr0(const PpuState& s)
{
	return s.cr_field(0);
}

} // namespace

// ---------------------------------------------------------------------------
// B (primary 18)
// ---------------------------------------------------------------------------

TEST(PpuBranch, BUnconditional)
{
	MemorySpace mem;
	PpuState s{mem};

	// b +0x20  (aa=0: target = cia + li)
	auto r = run_inst(s, b_form(0x20));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x20);

	// b +0x20, link : LR = ci+4
	s.nia = 0;
	r = run_inst(s, b_form(0x20, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x20);
	EXPECT_EQ(s.lr, 4);

	// b -0x10 (sign-extended LI, wraps below 0)
	s.nia = 0;
	r = run_inst(s, b_form(-0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0xFFFFFFF0ull);

	// b a8, link : absolute form ignores (stage) nia
	s.nia = 0;
	r = run_inst(s, b_form(8, true, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 8);
	EXPECT_EQ(s.lr, 4);
}

// ---------------------------------------------------------------------------
// BC (primary 16)
// ---------------------------------------------------------------------------

TEST(PpuBranch, BCAlways)
{
	MemorySpace mem;
	PpuState s{mem};

	// bc always: taken straight to +0x40
	s.nia = 0;
	auto r = run_inst(s, bc_form(BO_ALWAYS, 0, 0x40));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x40);

	// bc always, lk : LR = ci+4 regardless of direction
	s.nia = 0;
	r = run_inst(s, bc_form(BO_ALWAYS, 0, -0x40, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.lr, 4);
}

TEST(PpuBranch, BCCondition)
{
	MemorySpace mem;
	PpuState s{mem};

	// CR bit 0 (CR0.LT) set: bf (branch if false) must NOT take, LR still set
	s.cr_set_bit(0, true);
	s.nia = 0;
	auto r = run_inst(s, bc_form(BO_BF, 0, 0x40, false, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 4); // fall-through
	EXPECT_EQ(s.lr, 4);

	// CR bit 0 clear: bf takes
	s.cr_set_bit(0, false);
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BF, 0, 0x40));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x40);

	// CR bit 2 set: bt (branch if true) takes
	s.cr_set_bit(2, true);
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BT, 2, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x10);

	// CR bit 2 clear: bt falls through
	s.cr_set_bit(2, false);
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BT, 2, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 4);
}

TEST(PpuBranch, BCCtr)
{
	MemorySpace mem;
	PpuState s{mem};

	// bdnz: ctr 2 -> decrement to 1 -> branch
	s.ctr = 2;
	s.nia = 0;
	auto r = run_inst(s, bc_form(BO_BDNZ, 0, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x10);
	EXPECT_EQ(s.ctr, 1);

	// bdnz: ctr 1 -> decrement to 0 -> fall through, ctr cleared only once
	s.ctr = 1;
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BDNZ, 0, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 4);
	EXPECT_EQ(s.ctr, 0);

	// bdz: ctr 1 -> decrement to 0 -> branch
	s.ctr = 1;
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BDZ, 0, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x10);
	EXPECT_EQ(s.ctr, 0);

	// bdz: ctr 2 -> decrement to 1 -> fall through
	s.ctr = 2;
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BDZ, 0, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 4);
	EXPECT_EQ(s.ctr, 1);

	// bdnzt: ctr 2 and cr[4] set -> branch; ctr 2 with cr[4] clear -> fall
	s.ctr = 2;
	s.cr_set_bit(4, true);
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BDNZT, 4, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x10);

	s.ctr = 2;
	s.cr_set_bit(4, false);
	s.nia = 0;
	r = run_inst(s, bc_form(BO_BDNZT, 4, 0x10));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 4);
	EXPECT_EQ(s.ctr, 1);
}

// ---------------------------------------------------------------------------
// BCLR / BCCTR (primary 19)
// ---------------------------------------------------------------------------

TEST(PpuBranch, BCLR)
{
	MemorySpace mem;
	PpuState s{mem};

	// bclr: jump to LR, low two bits cleared
	s.lr = 0x00001234;
	s.nia = 0;
	auto r = run_inst(s, xl_form(0x010, BO_ALWAYS, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x1234);

	// bclrl: also set LR = ci+4
	s.lr = 0x00001000;
	s.nia = 0;
	r = run_inst(s, xl_form(0x010, BO_ALWAYS, 0, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x1000);
	EXPECT_EQ(s.lr, 4);

	// conditional bclr with cr bit clear on a bt-form -> fall through
	s.cr_set_bit(3, false);
	s.lr = 0x00001000;
	s.nia = 0;
	r = run_inst(s, xl_form(0x010, BO_BT, 3));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 4);
}

TEST(PpuBranch, BCCTR)
{
	MemorySpace mem;
	PpuState s{mem};

	// bcctr: jump to CTR (cleared to word alignment)
	s.ctr = 0x00008402;
	s.nia = 0;
	auto r = run_inst(s, xl_form(0x210, BO_ALWAYS, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x8400);

	// bcctrl: LR = ci+4
	s.ctr = 0x00000020;
	s.nia = 0;
	r = run_inst(s, xl_form(0x210, BO_ALWAYS, 0, true));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.nia, 0x20);
	EXPECT_EQ(s.lr, 4);
}

// ---------------------------------------------------------------------------
// MCRF
// ---------------------------------------------------------------------------

TEST(PpuBranch, Mcrf)
{
	MemorySpace mem;
	PpuState s{mem};

	// CR field 3 (bits that make up CR3) := CR5
	s.cr_saturate_field(3, true, false, true, true);
	s.cr_saturate_field(5, false, true, false, false);
	auto r = run_inst(s, mcrf_form(3, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.cr_field(3), 0b0100);
	EXPECT_EQ(s.cr_field(5), 0b0100);
}

// ---------------------------------------------------------------------------
// CR logical operations
// ---------------------------------------------------------------------------

TEST(PpuBranch, CrLogicals)
{
	MemorySpace mem;
	PpuState s{mem};
	s.cr = 0;
	EXPECT_EQ(s.cr_field(0), 0);

	// crnor 7, 1, 2  (NOT (a OR b)): 1|2 = 1 -> bit 7 = 0
	s.cr_set_bit(1, true);
	s.cr_set_bit(2, false);
	auto r = run_inst(s, xl_cr_form(0x021, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FALSE(s.cr_bit(7));

	// crandc 7, 1, 2 (a AND NOT b): 1 AND NOT 2 = 1
	r = run_inst(s, xl_cr_form(0x081, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(s.cr_bit(7));

	// crxor 7, 1, 2: 1 XOR 0 = 1
	r = run_inst(s, xl_cr_form(0x0c1, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(s.cr_bit(7));

	// crnand 7, 1, 2: NOT (1 AND 0) = 1
	r = run_inst(s, xl_cr_form(0x0e1, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(s.cr_bit(7));

	// crand 7, 1, 2: 1 AND 0 = 0
	r = run_inst(s, xl_cr_form(0x101, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FALSE(s.cr_bit(7));

	// creqv 7, 1, 2: NOT(1 XOR 0) = 0
	r = run_inst(s, xl_cr_form(0x121, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FALSE(s.cr_bit(7));

	// crorc 7, 1, 2: 1 OR NOT 0 = 1
	r = run_inst(s, xl_cr_form(0x1a1, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(s.cr_bit(7));

	// cror 7, 1, 2: 1 OR 0 = 1
	r = run_inst(s, xl_cr_form(0x1c1, 7, 1, 2));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_TRUE(s.cr_bit(7));
}

// ---------------------------------------------------------------------------
// MFCR / MFOCRF / MTOCRF / MTCRF
// ---------------------------------------------------------------------------

TEST(PpuBranch, MfcrMtcrf)
{
	MemorySpace mem;
	PpuState s{mem};

	s.cr_saturate_field(0, true, false, false, true); // 0b1001
	s.cr_saturate_field(7, false, true, false, false); // 0b0100

	// mfcr r3
	auto r = run_inst(s, x_mfcr(3, false));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], s.cr);

	// mfocrf r4, cr7 (single-field form, l11=1; crm = 0x01 selects CR7)
	s.gpr[0] = 0;
	r = run_inst(s, x_mfcr(4, true, 0x01));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], s.cr & (0xfull << 0));

	// mtocrf fxm=0xFF rs=r5 (wide form: copy all 8 fields)
	s.gpr[5] = 0x12345678;
	r = run_inst(s, x_mtcrf(5, 0xff, false));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.cr, 0x12345678);

	// mtcrf fxm=0x01 rs=r5 (only CR7)
	s.cr_saturate_field(0, true, true, true, true); // seed CR0
	s.gpr[5] = 0x00000000;
	r = run_inst(s, x_mtcrf(5, 0x01, false));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.cr_field(7), 0);
	EXPECT_EQ(s.cr_field(0), 0b1111); // untouched

	// MTCRF single-field form: l11=1 selects the single register form; the
	// fxm mask is still honored. fxm=0x08 selects CR4 only.
	s.cr = 0x0F0F0F0F;
	s.gpr[5] = 0x00005000; // 5 in the CR4 nibble (bits 12..15)
	r = run_inst(s, x_mtcrf(5, 0x08, true)); // CR4 only
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.cr_field(4), 5);
	EXPECT_EQ(s.cr_field(3), 0b1111); // untouched
}