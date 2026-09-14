#pragma once

#include "../interpreter.h"

namespace cellforge::ppu {

// Hardcoded x64 byte offsets into PpuState used by the emitted code.
//
// PpuState is deliberately not standard-layout (it begins with an internal
// memory reference), so `offsetof` is not usable here; these constants are
// validated against the real layout by tests/ppu/ppu_jit_tests.cpp before any
// JIT block runs.
namespace jit_off {
constexpr u32 gpr = 8;   // follows the 8-byte MemorySpace& member
constexpr u32 fpr = 264; // unused by the inline subset, kept for doc parity
constexpr u32 lr = 520;
constexpr u32 ctr = 528;
constexpr u32 cr = 536;   // u32
constexpr u32 xer = 540;  // u32
constexpr u32 nia = 592;  // u64
} // namespace jit_off

// Runs `state` like `ppu_run` but accelerates the supported inline instruction
// subset with translated x64 blocks (traced from the current `state.nia`),
// falling back to the interpreter single-step (`ppu_step`) for everything
// else. Termination, fault, and step-limit semantics are identical to
// `ppu_run`, so this is a drop-in replacement.
PpuRunResult ppu_run_jit(PpuState& state, u64 max_steps = 1ull << 22);

} // namespace cellforge::ppu