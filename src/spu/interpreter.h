#pragma once

#include "../debug/trace.h"
#include "decoder.h"
#include "state.h"

namespace cellforge::spu {

// Result of running the interpreter until the SPU stops, faults, or the step
// budget is exhausted.
struct SpuRunResult
{
	bool halted = false;
	bool illegal = false;
	bool memory_fault = false;
	bool step_limit = false;
	// The SPU was already stopped by a `SPU_RunCntl` stop when the run began, so no
	// instructions executed. Kept distinct from `halted` because the two publish
	// different `SPU_Status` bits: a RunCntl stop clears RUNNING and sets no
	// `STOPPED_BY_*` bit, while a halt sets `STOPPED_BY_HALT`
	// (`SPUThread.cpp:1385` versus `:6962`).
	bool stop_requested = false;
	bool channel_wait = false;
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
//   - on success it clears the stop flag a RunCtrl stop left behind, which is
//     `state -= cpu_flag::stop` (`RawSPUThread.cpp:28`) and is the only thing that
//     makes a stopped SPU restartable.
//
// Returns false without touching anything if the SPU is already running, which is
// the outer `~status & SPU_STATUS_RUNNING` test. The early-out sits *outside* the
// status write, matching the reference's nesting at `RawSPUThread.cpp:13` versus
// `:17-26`.
bool spu_try_start(SpuState& state);

// Applies the running->stopped transition from `SPU_RunCntl`, the reference's stop
// arm (`RawSPUThread.cpp:385-405`). Returns true if the transition happened.
//
// Upstream the write sets `cpu_flag::stop` and then spins on `status` until the SPU
// thread clears RUNNING via `cpu_return` (`SPUThread.cpp:1375-1391`), so the stop
// is a synchronous join from the PPU's point of view. There is no thread here to
// join, so the join is synthesized in the write: RUNNING is cleared, the NPC is
// published (`pc | interrupts_enabled`), no `STOPPED_BY_*` bit is set, and
// `SpuState::stop_requested` records `cpu_flag::stop` so the next scheduler slice
// does not auto-start the SPU. A stop that arrives while the SPU is not running is
// dropped, exactly as upstream.
bool spu_try_stop(SpuState& state);

// Executes exactly one instruction starting at `state.pc` (fetch, decode,
// dispatch, fall-through advance). Returns true if a step was consumed;
// returns false if the thread was already halted or the fetch faulted (the
// fault flags/`halted` are set in `state` in that case). Used by `spu_run`
// and as the interpreter single-step fallback for the SPU JIT.
bool spu_step(SpuState& state, debug::TraceRecorder* trace = nullptr, u32 slot = 0);

bool try_deliver_interrupt(SpuState& s, u32 next_pc);

// Executes instructions starting at `state.pc` (instructions are fetched
// big-endian from the local store). Stops when the SPU halts (STOP/STOPD/H*),
// hits an unknown or unimplemented instruction, exceeds `max_steps`, or is found
// already stopped by `SPU_RunCntl`.
//
// Also the publisher for `SPU_Status`/`SPU_NPC`: RUNNING is set for the duration
// of the batch, and cleared on exit with the matching `STOPPED_BY_*` bit and a
// published NPC. Exhausting the step budget is deliberately *not* a lifecycle
// event -- RUNNING stays set, meaning "has not stopped", so a later `spu_run`
// resumes rather than appearing to have exited.
SpuRunResult spu_run(SpuState& state, u64 max_steps = 1ull << 22,
                     debug::TraceRecorder* trace = nullptr, u32 slot = 0);

} // namespace cellforge::spu