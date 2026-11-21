#pragma once

#include "../debug/trace.h"
#include "decoder.h"
#include "state.h"

namespace cellforge::ppu {

// Result of running the interpreter until the PPU stops, faults, or the step
// budget is exhausted.
struct PpuRunResult
{
	bool halted = false;   // executed SC / trapped / fetched out of range
	bool illegal = false;  // unknown instruction or unaligned/out-of-range fetch
	bool blocked = false;  // a far jump parked the thread
	bool step_limit = false;
	bool fetch_fault = false;
	bool memory_fault = false;
	u32 illegal_pc = 0;
	u32 illegal_word = 0;
	u64 steps = 0;

	bool stopped() const
	{
		return halted || illegal || blocked || step_limit;
	}
};

// Executes exactly one instruction starting at `state.nia` (fetch, decode,
// dispatch, fall-through advance). Returns true if a step was consumed;
// returns false if the thread was already halted or the fetch faulted (the
// fault flags/`halted` are set in `state` in that case). Used by `ppu_run`
// and as the interpreter single-step fallback for the PPU JIT.
bool ppu_step(PpuState& state, debug::TraceRecorder* trace = nullptr, u32 trace_id = 0);

// Executes instructions starting at `state.nia`. Instructions are fetched
// big-endian from main memory at the 32-bit EA. Stops when the thread halts
// (SC system call, TDI/TWI/TD/TW trap), hits an unknown/unimplemented
// instruction, faults on an out-of-range memory access, or exceeds
// `max_steps`.
PpuRunResult ppu_run(PpuState& state, u64 max_steps = 1ull << 22,
                     debug::TraceRecorder* trace = nullptr, u32 trace_id = 0);

} // namespace cellforge::ppu