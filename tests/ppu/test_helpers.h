#pragma once

#include <cstdint>
#include <cstring>

#include "../../src/ppu/decoder.h"
#include "../../src/ppu/interpreter.h"
#include "../../src/memory/memory_space.h"

namespace cellforge::ppu {
namespace testutil {

using cellforge::memory::MemorySpace;

using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// ---------------------------------------------------------------------------
// Instruction encoders.
//
// Like the decoder (and RPCS3), "bit 0" is the most significant bit of the
// 32-bit instruction word. Fields are placed at their ISA positions, so the
// produced word is exactly the bytes RPCS3 would decode.
// ---------------------------------------------------------------------------

// D-form: primary, rt (or frt), ra, signed/unsigned 16-bit immediate.
inline u32 d_form(u32 prim, u32 rt, u32 ra, u32 imm16)
{
	return (prim << 26) | ((rt & 0x1f) << 21) | ((ra & 0x1f) << 16) | (imm16 & 0xffff);
}

// X-form: XO (10-bit), rt, ra, rb, OE, Rc.
inline u32 x_form(u32 xo, u32 rt, u32 ra, u32 rb, bool oe = false, bool rc = false)
{
	return (31u << 26) | ((rt & 0x1f) << 21) | ((ra & 0x1f) << 16) | ((rb & 0x1f) << 11) |
	       ((xo & 0x3ff) << 1) | (oe ? (1u << 10) : 0) | (rc ? 1u : 0);
}

inline u32 vx_form(u32 xo, u32 vd, u32 va, u32 vb)
{
	return (4u << 26) | ((vd & 0x1f) << 21) | ((va & 0x1f) << 16) | ((vb & 0x1f) << 11) |
	       (xo & 0x7ff);
}

inline u32 x_form_cmp(u32 xo, u32 crfd, bool l, u32 ra, u32 rb)
{
	return (31u << 26) | ((crfd & 7) << 23) | (l ? (1u << 21) : 0) | ((ra & 0x1f) << 16) |
	       ((rb & 0x1f) << 11) | ((xo & 0x3ff) << 1);
}

// D-form compare with immediate (CMPI primary 11, CMPLI primary 10).
inline u32 d_form_cmp(u32 prim, u32 crfd, bool l, u32 ra, u32 imm16)
{
	return (prim << 26) | ((crfd & 7) << 23) | (l ? (1u << 21) : 0) | ((ra & 0x1f) << 16) |
	       (imm16 & 0xffff);
}

// Trap forms: TW forward-declared below (XO 0x04), TD (XO 0x44).
inline u32 x_form_trap(u32 xo, u32 to, u32 ra, u32 rb)
{
	return x_form(xo, to, ra, rb);
}

inline u32 d_form_trap(u32 prim, u32 to, u32 ra, u32 imm16)
{
	return (prim << 26) | ((to & 0x1f) << 21) | ((ra & 0x1f) << 16) | (imm16 & 0xffff);
}

// X-form with an SPR field (MFSPR/MTSPR/MFTB). `n` is the SPR number read by
// the interpreter (0x001 XER, 0x008 LR, 0x009 CTR, 0x100 VRSAVE, 0x10c/0x10d
// TB); the raw field at bits 11..20 is the byte-swapped form of `n`.
inline u32 x_form_spr(u32 xo, u32 rt, u32 n)
{
	const u32 field = ((n & 0x1f) << 5) | (n >> 5);
	return (31u << 26) | ((rt & 0x1f) << 21) | (field << 11) | ((xo & 0x3ff) << 1);
}

// MFCR / MFOCRF (XO 0x013): l11 bit at position 20 selects the single-field form.
inline u32 x_mfcr(u32 rt, bool ocrf, u32 crm = 0xff)
{
	return (31u << 26) | ((rt & 0x1f) << 21) | ((crm & 0xff) << 12) |
	       ((ocrf ? 1u : 0u) << 20) | (0x013u << 1);
}

// MTCRF / MTOCRF (XO 0x090).
inline u32 x_mtcrf(u32 rs, u32 crm, bool single)
{
	return (31u << 26) | ((rs & 0x1f) << 21) | (crm << 12) | (0x090u << 1) | (single ? (1u << 20) : 0);
}

// M-form rotate-and-mask (RLWIMI primary 20, RLWINM 21, RLWNM 23).
inline u32 m_form(u32 prim, u32 rs, u32 ra, u32 sh, u32 mb, u32 me, bool rc = false)
{
	return (prim << 26) | ((rs & 0x1f) << 21) | ((ra & 0x1f) << 16) | ((sh & 0x1f) << 11) |
	       ((mb & 0x1f) << 6) | ((me & 0x1f) << 1) | (rc ? 1u : 0);
}

// B-form branch (primary 18): LI is the sign-extended 24-bit target.
inline u32 b_form(s64 li, bool aa = false, bool lk = false)
{
	return (18u << 26) | ((static_cast<u32>(li >> 2) & 0xffffff) << 2) | (aa ? (1u << 1) : 0) |
	       (lk ? 1u : 0);
}

// BC-form branch (primary 16).
inline u32 bc_form(u32 bo, u32 bi, s64 bd, bool aa = false, bool lk = false)
{
	return (16u << 26) | ((bo & 0x1f) << 21) | ((bi & 0x1f) << 16) |
	       ((static_cast<u32>(bd >> 2) & 0x3fff) << 2) | (aa ? (1u << 1) : 0) | (lk ? 1u : 0);
}

// XL-form: BCLR (XO 0x10), BCCTR (XO 0x210), or CR/logical ops.
inline u32 xl_form(u32 xo, u32 bo, u32 bi, bool lk = false)
{
	return (19u << 26) | ((bo & 0x1f) << 21) | ((bi & 0x1f) << 16) | ((xo & 0x3ff) << 1) |
	       (lk ? 1u : 0);
}

inline u32 xl_cr_form(u32 xo, u32 crbd, u32 crba, u32 crbb, bool lk = false)
{
	return (19u << 26) | ((crbd & 0x1f) << 21) | ((crba & 0x1f) << 16) | ((crbb & 0x1f) << 11) |
	       ((xo & 0x3ff) << 1) | (lk ? 1u : 0);
}

// MCRF (XO 0); crfs is 3-bit at bits 18..20 (BFA), crfd at bits 23..25 (BF).
inline u32 mcrf_form(u32 crfd, u32 crfs)
{
	return (19u << 26) | ((crfd & 7) << 23) | ((crfs & 7) << 18);
}

// DS-form (primary 58 = ld/ldu/lwa, 62 = std/stdu). ds is the 14-bit offset
// (full value; low two bits must be zero).
inline u32 ds_form(u32 prim, u32 rt, u32 ra, s64 ds, u32 xo)
{
	return (prim << 26) | ((rt & 0x1f) << 21) | ((ra & 0x1f) << 16) |
	       ((static_cast<u32>(ds >> 2) & 0x3fff) << 2) | (xo & 3);
}

// SC (primary 17); only lev=0 is supported.
inline u32 sc_form(u32 lev = 0)
{
	return (17u << 26) | ((lev & 0x7f) << 5);
}

// FP A-form (primary 59/63, 5-bit XO): frt, fra, frb, frc.
inline u32 fp_a_form(u32 prim, u32 xo, u32 frt, u32 fra, u32 frb, u32 frc, bool rc = false)
{
	return (prim << 26) | ((frt & 0x1f) << 21) | ((fra & 0x1f) << 16) | ((frb & 0x1f) << 11) |
	       ((frc & 0x1f) << 6) | ((xo & 0x1f) << 1) | (rc ? 1u : 0);
}

// FP X-form (primary 59/63 with 10-bit XO).
inline u32 fp_x_form(u32 prim, u32 xo, u32 frt, u32 fra, u32 frb, bool rc = false)
{
	return (prim << 26) | ((frt & 0x1f) << 21) | ((fra & 0x1f) << 16) | ((frb & 0x1f) << 11) |
	       ((xo & 0x3ff) << 1) | (rc ? 1u : 0);
}

// FP X-form compare (FCMPU/FCMPO/MCRFS): crfd (BF) sits at bits 23..25, not the
// full 5-bit frt slot, exactly like x_form_cmp for integer compares.
inline u32 fp_x_form_cmp(u32 prim, u32 xo, u32 crfd, u32 fra, u32 frb)
{
	return (prim << 26) | ((crfd & 7) << 23) | ((fra & 0x1f) << 16) | ((frb & 0x1f) << 11) |
	       ((xo & 0x3ff) << 1);
}

// FP D-form load/store (primary 48..55), frt in the rt slot.
inline u32 fp_d_form(u32 prim, u32 frt, u32 ra, u32 imm16)
{
	return d_form(prim, frt, ra, imm16);
}

// ---------------------------------------------------------------------------
// Execution helpers
// ---------------------------------------------------------------------------

// Write `word` (big-endian) at EA 0, clear termination flags, and run one
// instruction. Register/memory state is preserved for test staging.
inline PpuRunResult run_inst(PpuState& s, u32 word)
{
	s.halted = false;
	s.illegal = false;
	s.trap = false;
	s.nia = 0;
	u8* p = s.mem.ptr(0);
	p[0] = static_cast<u8>(word >> 24);
	p[1] = static_cast<u8>(word >> 16);
	p[2] = static_cast<u8>(word >> 8);
	p[3] = static_cast<u8>(word);
	return ppu_run(s, 1);
}

// Convenience: assert the instruction executed without halting/faulting. A
// step_limit means the single-instruction budget was consumed normally.
inline bool executed_ok(const PpuRunResult& r)
{
	return !r.halted && !r.illegal;
}

// Mixed interop between gpr/fpr staging helpers.
inline void set_fpr(PpuState& s, u32 fr, double v)
{
	u64 bits;
	std::memcpy(&bits, &v, sizeof(bits));
	s.fpr[fr] = bits;
}

inline double fpr_value(const PpuState& s, u32 fr)
{
	double v;
	std::memcpy(&v, &s.fpr[fr], sizeof(v));
	return v;
}

inline u64 fbits(double v)
{
	u64 bits;
	std::memcpy(&bits, &v, sizeof(bits));
	return bits;
}

} // namespace testutil
} // namespace cellforge::ppu