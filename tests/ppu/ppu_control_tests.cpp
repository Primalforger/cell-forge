#include <cstdint>

#include <gtest/gtest.h>

#include "test_helpers.h"

using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

constexpr u64 U64 = 0xFFFFFFFFFFFFFFFFull;

inline u32 cr0(const PpuState& s)
{
	return s.cr_field(0);
}

} // namespace

// ---------------------------------------------------------------------------
// TW / TWI (word traps)
// ---------------------------------------------------------------------------

TEST(PpuControl, TwiTrap)
{
	MemorySpace mem;
	PpuState s{mem};

	// twi 0x04, 4, 5 : trap if equal (EA-mode has no PPC SI imm today)
	s.gpr[4] = 5;
	auto r = run_inst(s, d_form_trap(0x03, 0x04, 4, 5));
	EXPECT_TRUE(s.trap);
	EXPECT_TRUE(r.halted);

	// twi 0x02, 4, 5 : unsigned less-than, not satisfied
	s.gpr[4] = 5;
	r = run_inst(s, d_form_trap(0x03, 0x02, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FALSE(s.trap);

	// twi 0x01, 4, signed positive check
	s.gpr[4] = U64;
	r = run_inst(s, d_form_trap(0x03, 0x01, 4, 5));
	EXPECT_TRUE(s.trap);
}

TEST(PpuControl, TwXTrap)
{
	MemorySpace mem;
	PpuState s{mem};

	// tw 0x08, 4, 5 : trap if r4 > r5 (signed)
	s.gpr[4] = 10;
	s.gpr[5] = 5;
	auto r = run_inst(s, x_form_trap(0x004, 0x08, 4, 5));
	EXPECT_TRUE(s.trap);
	EXPECT_TRUE(r.halted);

	// same inputs, tw 0x10 (signed less-than) -> no trap
	s.gpr[4] = 10;
	s.gpr[5] = 5;
	r = run_inst(s, x_form_trap(0x004, 0x10, 4, 5));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_FALSE(s.trap);
}

TEST(PpuControl, TdiTrap)
{
	MemorySpace mem;
	PpuState s{mem};

	// tdi 0x04, 4, 5 : 64-bit equal
	s.gpr[4] = 5;
	auto r = run_inst(s, d_form_trap(0x02, 0x04, 4, 5));
	EXPECT_TRUE(s.trap);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(s.gpr[4], 5);
}

// ---------------------------------------------------------------------------
// SC (system call)
// ---------------------------------------------------------------------------

TEST(PpuControl, Sc)
{
	MemorySpace mem;
	PpuState s{mem};

	s.gpr[11] = 0x555;
	auto r = run_inst(s, sc_form(0));
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(s.syscall, 0x555);

	// lev != 0 is invalid in this reference model
	s.gpr[11] = 0;
	r = run_inst(s, sc_form(1));
	EXPECT_TRUE(r.illegal);
	EXPECT_TRUE(r.halted);
}

// ---------------------------------------------------------------------------
// MFSPR / MTSPR / MFTB
// ---------------------------------------------------------------------------

TEST(PpuControl, SprMoves)
{
	MemorySpace mem;
	PpuState s{mem};

	// mtspr ctr, r4 ; mfspr r3, ctr
	s.gpr[4] = 0x1234;
	auto r = run_inst(s, x_form_spr(0x1d3, 4, 0x009));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.ctr, 0x1234);
	r = run_inst(s, x_form_spr(0x153, 3, 0x009));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x1234);

	// mtspr xer, r4 ; mfspr r3, xer (full word stored)
	s.xer = 0;
	s.gpr[4] = 0x00420010;
	r = run_inst(s, x_form_spr(0x1d3, 4, 0x001));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.xer, 0x00420010);
	r = run_inst(s, x_form_spr(0x153, 3, 0x001));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x00420010);

	// mtspr lr, r4
	s.gpr[4] = 0x0000A0A0;
	r = run_inst(s, x_form_spr(0x1d3, 4, 0x008));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.lr, 0x0000A0A0);

	// mfspr lr
	r = run_inst(s, x_form_spr(0x153, 3, 0x008));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x0000A0A0);

	// mtspr vrsave, r4
	s.gpr[4] = 0xF0F0F0F0;
	r = run_inst(s, x_form_spr(0x1d3, 4, 0x100));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.vrsave, 0xF0F0F0F0);

	// mfspr vrsave
	r = run_inst(s, x_form_spr(0x153, 3, 0x100));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0xF0F0F0F0);

	// unsupported SPR number is an illegal instruction
	r = run_inst(s, x_form_spr(0x153, 3, 0x123));
	EXPECT_TRUE(r.illegal);
}

TEST(PpuControl, Mftb)
{
	MemorySpace mem;
	PpuState s{mem};

	s.timebase = 0x0000ABCD'00000000ull;

	// mftb r3, 268 (TBR = timebase low)
	auto r = run_inst(s, x_form_spr(0x173, 3, 0x10c));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0);

	// mftbu r4, 269 (high)
	s.timebase = 0x0000ABCD'00000000ull;
	r = run_inst(s, x_form_spr(0x173, 4, 0x10d));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], 0x0000ABCD);
}

TEST(PpuControl, MfsprReadsTheTimeBaseLikeMftb)
{
	MemorySpace mem;
	PpuState s{mem};

	// mfspr uses the same encodings as mftb for TBR 268/269, and the reference
	// serves them from the time base too (`PPUInterpreter.cpp:4795-4796`).
	s.timebase = 0x0000ABCD'12345678ull;

	auto r = run_inst(s, x_form_spr(0x153, 3, 0x10c));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[3], 0x12345678u);

	r = run_inst(s, x_form_spr(0x153, 4, 0x10d));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(s.gpr[4], 0x0000ABCDu);
}

// ---------------------------------------------------------------------------
// Program-flow: nia alignment enforcement in the run loop
// ---------------------------------------------------------------------------

TEST(PpuControl, MisalignedFetch)
{
	MemorySpace mem;
	PpuState s{mem};

	s.nia = 2;
	auto r = ppu_run(s, 4);
	EXPECT_TRUE(r.illegal);
	EXPECT_TRUE(r.memory_fault);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.illegal_pc, 2);

	s.nia = 0x10000000; // past the end of RAM
	s.halted = false;
	s.illegal = false;
	r = ppu_run(s, 4);
	EXPECT_TRUE(r.illegal);
	EXPECT_EQ(r.illegal_pc, 0x10000000);
}

// ---------------------------------------------------------------------------
// Illegal / unknown opcodes
// ---------------------------------------------------------------------------

TEST(PpuControl, IllegalOp)
{
	MemorySpace mem;
	PpuState s{mem};

	// XO 0x002 is unassigned in the X-form map (0x7C000004)
	auto r = run_inst(s, x_form(0x002, 0, 0, 0));
	EXPECT_TRUE(r.illegal);
	EXPECT_FALSE(r.memory_fault);
	EXPECT_TRUE(r.halted);
}

// ---------------------------------------------------------------------------
// Renaming: r0 is a normal register value (rA==0 forms only chosen by encoders)
// ---------------------------------------------------------------------------

TEST(PpuControl, RunLimit)
{
	MemorySpace mem;
	PpuState s{mem};

	// Run a handful of NOPs (ori r0,r0,0) through the full loop.
	u8* p = s.mem.ptr(0);
	for (u32 i = 0; i < 8; i++)
	{
		const u32 w = d_form(0x18, 0, 0, 0);
		p[4 * i + 0] = static_cast<u8>(w >> 24);
		p[4 * i + 1] = static_cast<u8>(w >> 16);
		p[4 * i + 2] = static_cast<u8>(w >> 8);
		p[4 * i + 3] = static_cast<u8>(w);
	}
	s.nia = 0;
	auto r = ppu_run(s, 5);
	EXPECT_TRUE(r.step_limit);
	EXPECT_EQ(r.steps, 5);
	EXPECT_EQ(s.nia, 20);

	// Full run to the step budget
	s.halted = false;
	s.nia = 0;
	r = ppu_run(s, 8);
	EXPECT_TRUE(r.step_limit);
	EXPECT_EQ(r.steps, 8);
	EXPECT_EQ(s.nia, 32);
}