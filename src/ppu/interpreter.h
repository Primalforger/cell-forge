#pragma once

#include "decoder.h"
#include "state.h"

namespace cellforge::ppu {

// Result of running the interpreter until the PPU stops, faults, or the step
// budget is exhausted.
struct PpuRunResult
{
	bool halted = false;   // executed SC / trapped / fetched out of range
	bool illegal = false;  // unknown instruction or unaligned/out-of-range fetch
	bool step_limit = false;
	u32 illegal_pc = 0;
	u64 steps = 0;

	bool stopped() const
	{
		return halted || illegal || step_limit;
	}
};

// Executes instructions starting at `state.nia`. Instructions are fetched
// big-endian from main memory at the 32-bit EA. Stops when the thread halts
// (SC system call, TDI/TWI/TD/TW trap), hits an unknown/unimplemented
// instruction, faults on an out-of-range memory access, or exceeds
// `max_steps`.
PpuRunResult ppu_run(PpuState& state, u64 max_steps = 1ull << 22);

} // namespace cellforge::ppu