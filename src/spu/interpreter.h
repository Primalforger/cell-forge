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
	u32 signal = 0;
	u32 illegal_pc = 0;
	u64 steps = 0;

	bool stopped() const
	{
		return halted || illegal || step_limit;
	}
};

// Executes instructions starting at `state.pc` (instructions are fetched
// big-endian from the local store). Stops when the SPU halts (STOP/STOPD/H*),
// hits an unknown or unimplemented instruction, or exceeds `max_steps`.
SpuRunResult spu_run(SpuState& state, u64 max_steps = 1ull << 22);

} // namespace cellforge::spu