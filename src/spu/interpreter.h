#pragma once

#include "decoder.h"
#include "state.h"

namespace cellforge::spu {

// Result of running the interpreter until the SPU stops, faults, or the step
// budget is exhausted.
struct SpuRunResult
{
	bool halted = false;
	bool illegal = false;
	bool step_limit = false;
	// The run ended because a `SPU_RunCntl` stop request was pending, rather than
	// because the SPU halted. Kept distinct from `halted` because the two publish
	// different `SPU_Status` bits: a RunCntl stop clears RUNNING and sets no
	// `STOPPED_BY_*` bit, while a halt sets `STOPPED_BY_HALT`
	// (`SPUThread.cpp:1385` versus `:6962`).
	bool stop_requested = false;
	u32 signal = 0;
	u32 illegal_pc = 0;
	u64 steps = 0;

	bool stopped() const
	{
		return halted || illegal || step_limit || stop_requested;
	}
};

// Requests a stopped->running transition, the reference's `try_start`
// (`RawSPUThread.cpp:9-37`). Returns true if the transition happened.
//
// Three details are the reference's and not obvious:
//   - it does *not* consult `halted`/`illegal`. Starting an SPU that stopped on an
//     illegal instruction still sets RUNNING; the SPU thread is what notices.
//   - it *replaces* status rather than OR-ing into it, keeping only
//     `SPU_STATUS_IS_ISOLATED`. So a start clears `STOPPED_BY_STOP` and
//     `STOPPED_BY_HALT` on its way through.
//   - it clears the pending stop request, which is `state -= cpu_flag::stop`.
//
// That last one is *not* reproduced, and the omission is deliberate rather than an
// oversight. Upstream can reach it because its stop flag is set by paths CellForge
// does not have (`stop_and_signal` and the interrupt paths), so a stopped SPU can
// still carry one. Here `spu_try_stop` refuses to arm a request unless RUNNING is
// set, and every run that leaves RUNNING clear also consumes the request -- so by the
// time this function runs, `stop_requested` is provably false and clearing it would be
// dead code. Adding the clear anyway would be a statement about a mechanism that does
// not exist, which is the same mistake as the `status_npc_published` field this
// function's surroundings used to carry.
//
// Returns false without touching anything if the SPU is already running, which is
// the outer `~status & SPU_STATUS_RUNNING` test. The early-out sits *outside* the
// status write, matching the reference's nesting at `RawSPUThread.cpp:13` versus
// `:17-26`.
bool spu_try_start(SpuState& state);

// Requests a running->stopped transition from `SPU_RunCntl`, the reference's stop
// arm (`RawSPUThread.cpp:385-405`). Returns true if a request was recorded.
//
// The reference then spins until the SPU clears RUNNING, so the stop is a
// synchronous join. There is no thread here to join, so the request is recorded and
// the owning run loop acts on it -- see `SpuState::stop_requested`. A request that
// arrives while the SPU is not running is dropped, exactly as upstream.
bool spu_try_stop(SpuState& state);

// Executes exactly one instruction starting at `state.pc` (fetch, decode,
// dispatch, fall-through advance). Returns true if a step was consumed;
// returns false if the thread was already halted or the fetch faulted (the
// fault flags/`halted` are set in `state` in that case). Used by `spu_run`
// and as the interpreter single-step fallback for the SPU JIT.
bool spu_step(SpuState& state);

// Executes instructions starting at `state.pc` (instructions are fetched
// big-endian from the local store). Stops when the SPU halts (STOP/STOPD/H*),
// hits an unknown or unimplemented instruction, exceeds `max_steps`, or is asked
// to stop by `SPU_RunCntl`.
//
// Also the publisher for `SPU_Status`/`SPU_NPC`: RUNNING is set for the duration
// of the batch, and cleared on exit with the matching `STOPPED_BY_*` bit and a
// published NPC. Exhausting the step budget is deliberately *not* a lifecycle
// event -- RUNNING stays set, meaning "has not stopped", so a later `spu_run`
// resumes rather than appearing to have exited.
SpuRunResult spu_run(SpuState& state, u64 max_steps = 1ull << 22);

} // namespace cellforge::spu