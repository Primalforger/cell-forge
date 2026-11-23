#pragma once

#include "../interpreter.h"

namespace cellforge::spu {

// Hardcoded x64 byte offsets into SpuState used by the emitted code.
//
// SpuState is standard-layout, but these constants are pinned by hand (and
// validated against the real layout by tests/spu/spu_jit_tests.cpp before any
// JIT block runs) to keep the JIT independent of compiler layout decisions:
//   ls  = LocalStore::data (0x40000 bytes)
//   r   = r[128]           (each VReg is 16 bytes)
//   pc/booleans/u32s follow in declaration order with natural alignment.
namespace jit_off {
inline constexpr u32 ls = 0;
inline constexpr u32 r = 0x40000;
inline constexpr u32 pc = 0x40800;
inline constexpr u32 halted = 0x40804;
inline constexpr u32 illegal = 0x40805;
inline constexpr u32 halted_by_halt = 0x40806;
inline constexpr u32 illegal_pc = 0x40808;
inline constexpr u32 signal_code = 0x4080C;
inline constexpr u32 interrupt_enabled = 0x40810;
inline constexpr u32 srr0 = 0x40814;
} // namespace jit_off

// Runs `state` like `spu_run` but accelerates the supported inline instruction
// subset with translated x64 blocks (traced from the current `state.pc`),
// falling back to the interpreter single-step (`spu_step`) for everything
// else. Termination, fault, and step-limit semantics are identical to
// `spu_run`, so this is a drop-in replacement.
SpuRunResult spu_run_jit(SpuState& state, u64 max_steps = 1ull << 22);

} // namespace cellforge::spu