#pragma once

#include "ppu_types.h"

#include <array>
#include <cstddef>

namespace cellforge::memory {
class MemorySpace;
}

namespace cellforge::kernel {
class PpuKernel;
}

namespace cellforge::ppu {

// Intercept table for guest addresses that stand for a host module export.
// Owned by whoever built the device registry; see far_jump.h.
class FarJumpTable;

// Condition Register (CR) field number for integer compares written by the
// "record" variants of fixed-point instructions.

// Holds the complete execution state of one PPU (PPE hardware thread).
//
// Reference-implementation notes (mirroring the current scope of the roadmap):
//  - `gpr[0]` is a normal register (the "r0 means zero in EA computation" rule
//    is applied at each load/store/branch, exactly like RPCS3);
//  - the CR is packed in a u32 with the same convention as RPCS3
//    `ppu_thread.cr`: CR bit `i` lives at bit `(31 - i)`, so field `n` (the
//    integer compare result LT/GT/EQ/SO) occupies the nibble
//    `[31 - 4n .. 28 - 4n]` with LT at the most significant end.
//  - the XER is a u32: SO=bit31, OV=bit30, CA=bit29, byte count = bits[16..22];
//  - the FPSCR keeps only the FPCC (fl/fg/fe/fu at bits 16..19) and the
//    FEX/VX/FI bits used by the fused/scalar helpers we implemented; the full
//    exception model is out of scope.
//  - `memory` must be attached before any MPU/MMIO access; loads/stores fault
//    the thread if the effective address is outside main RAM.
struct PpuState
{
	memory::MemorySpace& mem;

	std::array<u64, 32> gpr{};
	std::array<u64, 32> fpr{}; // double bit patterns (cleared to +0.0)
	u64 lr = 0;
	u64 ctr = 0;
	u32 cr = 0;    // CR bit (31-i) == CR[i]
	u32 xer = 0;   // SO(31) | OV(30) | CA(29) | byte count bits[16..22]
	u32 fpscr = 0; // FPCC fl(16) fg(17) fe(18) fu(19)

	u32 msr = 0;
	u32 srr0 = 0;
	u32 srr1 = 0;
	u32 dar = 0;
	u32 dsisr = 0;
	u64 dec = 0; // decrementer (not yet driven by a timer)
	u32 vrsave = 0xffffffff;
	u64 timebase = 0; // MFTB source (not yet driven by a timer)

	u64 nia = 0; // next instruction address (current PC during a step)
	u64 syscall = 0; // op_sc syscall id from r11

	// Termination / result flags (SPU-style).
	bool halted = false;
	bool illegal = false;
	bool trap = false; // tdi/twi/td/tw fired
	bool fetch_fault = false;
	u64 illegal_pc = 0;
	u32 illegal_word = 0;

	// ---- Host-side attachment -----------------------------------------------
	//
	// These two live at the *end* of the struct deliberately. The JIT hardcodes
	// byte offsets into the register spill image (`jit_off` in jit/jit.h), and
	// `PpuJit.StateOffsetsAreExact` pins them, so nothing may be inserted ahead of
	// `nia`. Both are set by the driver rather than executed, and neither is part
	// of the architectural state.

	// Guest addresses that stand for a host module export. Null means the PPU has
	// no device layer attached, which is the case for every test that is not about
	// dispatch; `ppu_step` then only ever sees ordinary code.
	//
	// Borrowed, like `mem`: the table belongs to the machine, outlives the thread,
	// and is not reset by `clear()`.
	FarJumpTable* far_jumps = nullptr;

	// Monotonic milliseconds for `CallContext`, forwarded to export handlers.
	// Supplied by the driver for the same reason `CallContext` takes it as a
	// parameter: an export whose behaviour depends on the clock must stay
	// testable.
	std::uint64_t now_ms = 0;

	// The LV2 service layer running this thread, if any. Borrowed, like
	// `far_jumps`, and refreshed before each scheduler quantum. It lets a
	// module export reached through a far jump consult kernel-owned state
	// (process TLS, the virtual clock, the current thread id) without the
	// registry holding a pointer to a kernel that may outlive it or not exist.
	kernel::PpuKernel* kernel = nullptr;

	std::array<std::array<u64, 2>, 32> vr{};
	u32 vscr = 0;

	// Set by an export handler that cannot finish synchronously (a far jump
	// reached a blocking service such as sys_lwcond_wait). The driver stops the
	// quantum, parks the thread, and resumes it at the already-positioned `nia`
	// once another thread wakes it.
	bool blocked = false;
	bool memory_fault = false;

	// ---- Condition Register helpers ----------------------------------------

	bool cr_bit(u32 i) const
	{
		return (cr >> (31 - i)) & 1;
	}

	void cr_set_bit(u32 i, bool v)
	{
		const u32 mask = 1u << (31 - i);
		cr = v ? (cr | mask) : (cr & ~mask);
	}

	// Field n value packed 0bLSGT (bit0=LT=MSB ..., bit3=SO)=0bLTGT EQ SO? no:
	// integer-convention: 0bLT GT EQ SO.
	u32 cr_field(u32 n) const
	{
		return (cr >> (28 - 4 * n)) & 0xf;
	}

	void cr_saturate_field(u32 n, bool lt, bool gt, bool eq, bool so)
	{
		const u32 v = u32(lt) << 3 | u32(gt) << 2 | u32(eq) << 1 | u32(so);
		const u32 shift = 28 - 4 * n;
		cr = (cr & ~(0xfull << shift)) | (v << shift);
	}

	void cr_saturate_from_fp(u32 n, bool lt, bool gt, bool eq, bool un)
	{
		cr_saturate_field(n, lt, gt, eq, un);
	}

	// ---- XER helpers --------------------------------------------------------

	bool xer_so() const
	{
		return (xer >> 31) & 1;
	}

	bool xer_ov() const
	{
		return (xer >> 30) & 1;
	}

	bool xer_ca() const
	{
		return (xer >> 29) & 1;
	}

	u32 xer_cnt() const
	{
		return (xer >> 16) & 0x7f;
	}

	void xer_set_so(bool v)
	{
		constexpr u32 so = 1u << 31;
		xer = v ? (xer | so) : (xer & ~so);
	}

	// OV is sticky with SO per the ISA: setting OV always ORs SO.
	void xer_set_ov(bool v)
	{
		constexpr u32 ov = 1u << 30;
		xer = v ? (xer | ov) : (xer & ~ov);
		if (v)
		{
			xer_set_so(true);
		}
	}

	void xer_set_ca(bool v)
	{
		constexpr u32 ca = 1u << 29;
		xer = v ? (xer | ca) : (xer & ~ca);
	}

	void xer_set_cnt(u32 v)
	{
		xer = (xer & ~(0x7full << 16)) | ((v & 0x7f) << 16);
	}

	// ---- FPSCR helpers -------------------------------------------------------

	bool fpscr_fl() const
	{
		return (fpscr >> 16) & 1;
	}

	bool fpscr_fg() const
	{
		return (fpscr >> 17) & 1;
	}

	bool fpscr_fe() const
	{
		return (fpscr >> 18) & 1;
	}

	bool fpscr_fu() const
	{
		return (fpscr >> 19) & 1;
	}

	void fpscr_set_fpcc(bool fl, bool fg, bool fe, bool fu)
	{
		fpscr = (fpscr & ~(0xfull << 16)) | (u32(fl) << 16) | (u32(fg) << 17) | (u32(fe) << 18) |
		        (u32(fu) << 19);
	}

	void clear()
	{
		gpr.fill(0);
		lr = 0;
		ctr = 0;
		cr = 0;
		xer = 0;
		fpscr = 0;
		msr = 0;
		srr0 = 0;
		srr1 = 0;
		dar = 0;
		dsisr = 0;
		dec = 0;
		vrsave = 0xffffffff;
		timebase = 0;
		nia = 0;
		syscall = 0;
		blocked = false;
		halted = false;
		illegal = false;
		trap = false;
		fetch_fault = false;
		memory_fault = false;
		illegal_pc = 0;
		illegal_word = 0;
		for (auto& reg : vr)
		{
			reg = {};
		}
		vscr = 0;
	}
};

} // namespace cellforge::ppu