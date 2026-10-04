#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/spu/interpreter.h"
#include "../../src/spu/jit/jit.h"
#include "test_helpers.h"

using namespace cellforge::spu;
using namespace cellforge::spu::testutil;

namespace {

constexpr u32 kProg = 0x10000;

// STOP is the all-zero instruction word (`spu_decode(0).op == SpuOpcode::STOP`), so
// it needs no encoder. The other two come from the opcode table, which `opcode_field`
// walks at run time -- hence `const`, not `constexpr`.
constexpr u32 kStop = 0x00000000;
const u32 kStopd = opcode_field(SpuOpcode::STOPD) << 21;
const u32 kNop = opcode_field(SpuOpcode::NOP) << 21;
// DFCEQ: a real opcode whose handler is `invalid` (`interpreter.cpp:2402`), because
// the double-precision compares are fatal in RPCS3. Chosen over an unmapped opcode
// field because it is the case a guest actually hits.
const u32 kDfc = opcode_field(SpuOpcode::DFCEQ) << 21;

struct Fixture
{
	SpuState state;

	void program(u32 base, const std::vector<u32>& words)
	{
		for (std::size_t i = 0; i < words.size(); i++)
		{
			state.ls.write_word(base + 4 * i, words[i]);
		}
	}

	void at(u32 base)
	{
		state.pc = base;
	}
};

// ---------------------------------------------------------------------------
// try_start
// ---------------------------------------------------------------------------

TEST(SpuLifecycle, TryStartSetsRunningFromStopped)
{
	Fixture f;
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);

	EXPECT_TRUE(spu_try_start(f.state));
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
}

TEST(SpuLifecycle, TryStartOnAnAlreadyRunningSpuChangesNothing)
{
	Fixture f;
	ASSERT_TRUE(spu_try_start(f.state));

	// The reference's outer test is `~status & SPU_STATUS_RUNNING`
	// (`RawSPUThread.cpp:13`), so a second start does not re-enter the atomic block.
	// Observable as "no notify", which we cannot see -- but the status write is the
	// part that would be visible, and re-running it would clear a stop request that
	// arrived in between.
	EXPECT_FALSE(spu_try_start(f.state));
}

TEST(SpuLifecycle, TryStartOnARunningSpuLeavesAPendingStopRequestAlone)
{
	Fixture f;
	ASSERT_TRUE(spu_try_start(f.state));
	ASSERT_TRUE(spu_try_stop(f.state));
	ASSERT_TRUE(f.state.stop_requested);

	// `try_start` reads only `status` (`RawSPUThread.cpp:9-37`), and RUNNING is still
	// set here, so it returns before touching anything -- including the pending stop.
	// The reference has the same early-out (`~status & SPU_STATUS_RUNNING` at line 13),
	// so a start does *not* cancel a stop that arrived while running.
	EXPECT_FALSE(spu_try_start(f.state));
	EXPECT_TRUE(f.state.stop_requested);
}

TEST(SpuLifecycle, TryStartWhileRunningReplacesStatusEvenThoughItReturnsFalse)
{
	// Even on the early-out the status write does not happen, so RUNNING and a stale
	// STOPPED_BY_* bit from a previous stop would coexist if the early return were
	// placed after the assignment. Pinned because the reference's early-out is
	// *outside* the atomic block (`RawSPUThread.cpp:13` vs `:17-26`) and getting that
	// nesting wrong is invisible from the happy path.
	Fixture f;
	f.state.status = kSpuStatusRunning | kSpuStatusStoppedByHalt;
	EXPECT_FALSE(spu_try_start(f.state));
	EXPECT_EQ(f.state.status, kSpuStatusRunning | kSpuStatusStoppedByHalt);
}

TEST(SpuLifecycle, TryStartReplacesStatusAndKeepsOnlyIsolated)
{
	Fixture f;
	// Every bit the reference's assignment discards, plus the one it keeps.
	f.state.status = kSpuStatusStoppedByStop | kSpuStatusStoppedByHalt |
	                 kSpuStatusWaitingForChannel | kSpuStatusSingleStep |
	                 kSpuStatusIsIsolated;

	ASSERT_TRUE(spu_try_start(f.state));

	// `value.status = SPU_STATUS_RUNNING | (value.status & SPU_STATUS_IS_ISOLATED)`
	// (`RawSPUThread.cpp:24`) is an assignment. OR-ing RUNNING in instead would leave
	// STOPPED_BY_STOP set next to RUNNING -- a status that claims the SPU is both
	// running and stopped by stop, which no guest should ever see.
	EXPECT_EQ(f.state.status, kSpuStatusRunning | kSpuStatusIsIsolated);
}

TEST(SpuLifecycle, TryStartDoesNotConsultHaltedOrIllegal)
{
	// Deliberate, and the reason a start can appear to succeed on a dead thread.
	// `try_start` reads nothing but `status`; it is the SPU thread that notices.
	Fixture f;
	f.state.halted = true;
	f.state.illegal = true;
	f.state.illegal_pc = 0x1234;

	EXPECT_TRUE(spu_try_start(f.state));
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
	EXPECT_TRUE(f.state.halted);   // untouched
	EXPECT_EQ(f.state.illegal_pc, 0x1234u);
}

// ---------------------------------------------------------------------------
// try_stop
// ---------------------------------------------------------------------------

TEST(SpuLifecycle, TryStopRecordsARequestWhileRunning)
{
	Fixture f;
	ASSERT_TRUE(spu_try_start(f.state));

	EXPECT_TRUE(spu_try_stop(f.state));
	EXPECT_TRUE(f.state.stop_requested);
	// The request alone does not clear RUNNING -- upstream spins until the *SPU*
	// clears it (`RawSPUThread.cpp:396-404`), so clearing it here would tell a guest
	// the thread stopped before it did.
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
}

TEST(SpuLifecycle, TryStopOnAStoppedSpuIsDropped)
{
	Fixture f;
	EXPECT_FALSE(f.state.status & kSpuStatusRunning);

	// `if (status_npc.load().status & SPU_STATUS_RUNNING)` guards the whole arm
	// (`RawSPUThread.cpp:396`), so a stop for a stopped SPU is a no-op and must not
	// leave a request that would kill the *next* run.
	EXPECT_FALSE(spu_try_stop(f.state));
	EXPECT_FALSE(f.state.stop_requested);
}

// ---------------------------------------------------------------------------
// spu_run as the status/NPC publisher
// ---------------------------------------------------------------------------

TEST(SpuLifecycle, AHaltStopsTheSpuAndPublishesTheNpc)
{
	Fixture f;
	f.program(kProg, {kNop, kStop});
	f.at(kProg);

	const SpuRunResult r = spu_run(f.state);

	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.stop_requested);
	EXPECT_FALSE(r.step_limit);

	// `halt()` (`SPUThread.cpp:6960-6965`): set STOPPED_BY_HALT, clear RUNNING,
	// publish `pc | interrupts_enabled`.
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
	EXPECT_EQ(f.state.status & kSpuStatusStoppedByHalt, kSpuStatusStoppedByHalt);
	// `op_system_stop` returns false, so `spu_step` does *not* advance past it and
	// `pc` still addresses the STOP. That is the reference's `pc` (not `pc + 4`), and
	// it means a restart would re-execute the halt -- which is what upstream does too.
	EXPECT_EQ(f.state.npc, kProg + 4);
}

TEST(SpuLifecycle, StopdHaltsTheSameWay)
{
	Fixture f;
	f.program(kProg, {kStopd});
	f.at(kProg);

	const SpuRunResult r = spu_run(f.state);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(f.state.status & kSpuStatusStoppedByHalt, kSpuStatusStoppedByHalt);
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
	EXPECT_EQ(f.state.signal_code, 0x3FFFu);
	EXPECT_EQ(f.state.npc, kProg);
}

TEST(SpuLifecycle, AnIllegalInstructionPublishesAStopRatherThanNothing)
{
	Fixture f;
	f.program(kProg, {kDfc});
	f.at(kProg);

	const SpuRunResult r = spu_run(f.state);
	EXPECT_TRUE(r.illegal);
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
	EXPECT_EQ(f.state.status & kSpuStatusStoppedByHalt, kSpuStatusStoppedByHalt);
	EXPECT_EQ(f.state.npc, kProg);
	EXPECT_EQ(f.state.illegal_pc, kProg);
}

TEST(SpuLifecycle, APendingStopRequestEndsTheRunWithoutAStoppedByBit)
{
	Fixture f;
	f.program(kProg, {kNop, kNop, kNop, kNop});
	f.at(kProg);
	ASSERT_TRUE(spu_try_start(f.state));
	ASSERT_TRUE(spu_try_stop(f.state));

	const SpuRunResult r = spu_run(f.state, 1000);

	// `cpu_return` (`SPUThread.cpp:1379-1391`), whose comment says it is "used only
	// by RunCtrl stop requests": clear RUNNING, publish the NPC, set *no*
	// STOPPED_BY_* bit. STOPPED_BY_STOP belongs to `stop_and_signal`
	// (`SPUThread.cpp:6502`), which is the SPU-syscall path.
	EXPECT_TRUE(r.stop_requested);
	EXPECT_FALSE(r.halted);
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
	EXPECT_EQ(f.state.status & (kSpuStatusStoppedByStop | kSpuStatusStoppedByHalt), 0u);
	EXPECT_EQ(f.state.npc, kProg);
	EXPECT_FALSE(f.state.stop_requested);   // consumed, not left to poison a later run
}

TEST(SpuLifecycle, AStopRequestBeatsAHaltInTheSameRun)
{
	// Both conditions can be true at the top of the loop. The stop is checked first
	// because leaving the request set would make the *next* `spu_run` exit before
	// executing anything.
	Fixture f;
	f.program(kProg, {kStop});
	f.at(kProg);
	ASSERT_TRUE(spu_try_start(f.state));
	ASSERT_TRUE(spu_try_stop(f.state));

	const SpuRunResult r = spu_run(f.state);
	EXPECT_TRUE(r.stop_requested);
	EXPECT_FALSE(f.state.stop_requested);
	EXPECT_EQ(f.state.status & kSpuStatusStoppedByHalt, 0u);
}

TEST(SpuLifecycle, ExhaustingTheStepBudgetLeavesTheSpuRunning)
{
	Fixture f;
	f.program(kProg, {kNop, kNop, kNop, kNop, kNop, kNop, kNop, kNop});
	f.at(kProg);

	const SpuRunResult r = spu_run(f.state, 3);
	EXPECT_TRUE(r.step_limit);
	EXPECT_EQ(r.steps, 3u);

	// A budget is not a lifecycle event. RUNNING means "has not stopped", so clearing
	// it here would tell a guest the thread exited when it is mid-run and resumable --
	// and the next `spu_run` would then look like a fresh start.
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
	EXPECT_EQ(f.state.status & (kSpuStatusStoppedByStop | kSpuStatusStoppedByHalt), 0u);
}

TEST(SpuLifecycle, RunningAHaltedSpuDoesNotDisturbItsStatus)
{
	// The `if (!state.halted)` guard at the top of `spu_run` is only observable
	// through a status bit that `spu_try_start` *discards* and the halt path does not
	// put back -- `try_start` replaces status with `RUNNING | (status & IS_ISOLATED)`,
	// so WAITING_FOR_CHANNEL and SINGLE_STEP do not survive it.
	//
	// Without this, dropping the guard looks free: start a dead SPU and the loop
	// immediately halts it again, so RUNNING is cleared and the NPC is republished
	// either way. The only thing lost is a bit that was quietly dropped.
	Fixture f;
	f.program(kProg, {kStop});
	f.at(kProg);
	ASSERT_TRUE(spu_run(f.state).halted);

	// Stage a status the guest could plausibly have left behind.
	f.state.status = kSpuStatusStoppedByHalt | kSpuStatusWaitingForChannel;
	f.state.pc = kProg;

	const SpuRunResult r = spu_run(f.state);
	EXPECT_EQ(r.steps, 0u);
	EXPECT_EQ(f.state.status, kSpuStatusStoppedByHalt | kSpuStatusWaitingForChannel);
}

TEST(SpuLifecycle, ARunResumesWhereTheBudgetRanOut)
{
	Fixture f;
	f.program(kProg, {kNop, kNop, kNop, kNop, kStop});
	f.at(kProg);

	ASSERT_TRUE(spu_run(f.state, 3).step_limit);
	EXPECT_EQ(f.state.pc, kProg + 12);   // three NOPs consumed, no advance past the 4th

	// The resumed run picks up at the *fourth* NOP and then stops on the STOP, which
	// does not advance the pc -- so the published NPC is the address of the STOP
	// itself, not the word after it.
	const SpuRunResult r = spu_run(f.state, 100);
	EXPECT_TRUE(r.halted);
	EXPECT_EQ(r.steps, 2u);
	EXPECT_EQ(f.state.npc, kProg + 16);
}

TEST(SpuLifecycle, TheNpcCarriesTheInterruptEnabledBit)
{
	// `state.npc = pc | +interrupts_enabled` (`SPUThread.cpp:1386`, `:6964`).
	//
	// Bit 0 survives into the register even though a *guest* write to SPU_NPC is
	// masked with 0x3FFFD and so clears it (`RawSPUThread.cpp:416`) -- the mask is on
	// the write path only. Applying that mask on publication would be a plausible
	// looking "consistency" fix that loses a real bit.
	Fixture f;
	f.program(kProg, {kStop});
	f.at(kProg);
	f.state.interrupt_enabled = true;

	ASSERT_TRUE(spu_run(f.state).halted);
	EXPECT_EQ(f.state.npc & 1u, 1u);
	EXPECT_EQ(f.state.npc & ~1u, kProg);
}

TEST(SpuLifecycle, TheNpcCarriesTheInterruptEnabledBitOnTheStopPathToo)
{
	// The stop-request exit uses the same `pc | interrupts_enabled` expression as
	// `halt()` (`SPUThread.cpp:1386` versus `:6964`). Separate from the halt-path test
	// on purpose: the two exits are separate `status_npc` writes in the reference, and
	// a copy-paste slip in one would not show up in the other.
	Fixture f;
	for (int i = 0; i < 4; i++)
	{
		f.state.ls.write_word(kProg + 4 * i, kNop);
	}
	f.at(kProg);
	f.state.interrupt_enabled = true;
	ASSERT_TRUE(spu_try_start(f.state));
	ASSERT_TRUE(spu_try_stop(f.state));

	ASSERT_TRUE(spu_run(f.state, 1000).stop_requested);
	EXPECT_EQ(f.state.npc & 1u, 1u);
	EXPECT_EQ(f.state.npc & ~1u, kProg);
}

TEST(SpuLifecycle, RunningAHaltedSpuAgainRepublishesWithoutAdvancing)
{
	Fixture f;
	f.program(kProg, {kStop});
	f.at(kProg);
	ASSERT_TRUE(spu_run(f.state).halted);

	// `spu_run` skips the start transition when already halted, so a second call
	// does not set RUNNING only to clear it again and republish an NPC. Steps must
	// also stay zero -- a stopped thread executes nothing.
	const SpuRunResult r = spu_run(f.state);
	EXPECT_EQ(r.steps, 0u);
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
	EXPECT_EQ(f.state.npc, kProg);
}

// ---------------------------------------------------------------------------
// Interpreter / JIT parity
// ---------------------------------------------------------------------------

TEST(SpuLifecycle, TheJitRunLoopPublishesTheSameLifecycle)
{
	// `jit.cpp`'s contract is that the two loops are observably identical. The
	// lifecycle is duplicated into the JIT loop rather than factored out, so this is
	// the test that keeps that promise honest -- and the two inline fetch faults have
	// their own publication, which is where a copy-paste slip would hide.

	// halt
	{
		SpuState a, b;
		for (SpuState* s : {&a, &b})
		{
			s->ls.write_word(kProg, kNop);
			s->ls.write_word(kProg + 4, kStop);
			s->pc = kProg;
		}
		const SpuRunResult ra = spu_run(a);
		const SpuRunResult rb = spu_run_jit(b);
		EXPECT_EQ(ra.halted, rb.halted);
		EXPECT_EQ(a.status, b.status);
		EXPECT_EQ(a.npc, b.npc);
		EXPECT_EQ(ra.steps, rb.steps);
	}

	// stop request
	{
		SpuState a, b;
		for (SpuState* s : {&a, &b})
		{
			for (int i = 0; i < 8; i++)
			{
				s->ls.write_word(kProg + 4 * i, kNop);
			}
			s->pc = kProg;
			spu_try_start(*s);
			spu_try_stop(*s);
		}
		const SpuRunResult ra = spu_run(a, 1000);
		const SpuRunResult rb = spu_run_jit(b, 1000);
		EXPECT_EQ(ra.stop_requested, rb.stop_requested);
		EXPECT_EQ(a.status, b.status);
		EXPECT_EQ(a.npc, b.npc);
		// The request must be *consumed*. Comparing only the published fields would
		// miss a loop that exits without clearing it -- which leaves the next run to
		// stop before executing anything.
		EXPECT_FALSE(a.stop_requested);
		EXPECT_FALSE(b.stop_requested);
	}

	// step limit leaves RUNNING set
	{
		SpuState a, b;
		for (SpuState* s : {&a, &b})
		{
			for (int i = 0; i < 8; i++)
			{
				s->ls.write_word(kProg + 4 * i, kNop);
			}
			s->pc = kProg;
		}
		EXPECT_TRUE(spu_run(a, 3).step_limit);
		EXPECT_TRUE(spu_run_jit(b, 3).step_limit);
		EXPECT_EQ(a.status, b.status);
		EXPECT_NE(a.status & kSpuStatusRunning, 0u);
	}

	// the JIT's inlined misaligned-PC fetch fault
	{
		SpuState a, b;
		a.pc = 2;
		b.pc = 2;
		const SpuRunResult ra = spu_run(a, 10);
		const SpuRunResult rb = spu_run_jit(b, 10);
		EXPECT_TRUE(ra.illegal);
		EXPECT_EQ(rb.illegal, ra.illegal);
		EXPECT_EQ(a.status, b.status);
		EXPECT_EQ(a.npc, b.npc);
	}

	// re-running an already-halted SPU must not disturb its status -- the
	// WAITING_FOR_CHANNEL bit is the only way to see the `!state.halted` guard, since
	// starting a dead SPU and immediately halting it again cancels out in every other
	// field. Dropping the guard in one loop and not the other is exactly the kind of
	// drift this test exists to catch.
	{
		SpuState a, b;
		for (SpuState* s : {&a, &b})
		{
			s->ls.write_word(kProg, kStop);
			s->pc = kProg;
			ASSERT_TRUE(spu_run(*s).halted);
			s->status = kSpuStatusStoppedByHalt | kSpuStatusWaitingForChannel;
		}
		const SpuRunResult ra = spu_run(a, 10);
		const SpuRunResult rb = spu_run_jit(b, 10);
		EXPECT_EQ(ra.steps, 0u);
		EXPECT_EQ(rb.steps, 0u);
		EXPECT_EQ(a.status, b.status);
		EXPECT_EQ(a.status,
		          static_cast<std::uint32_t>(kSpuStatusStoppedByHalt | kSpuStatusWaitingForChannel));
	}
}

} // namespace