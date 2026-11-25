#include "interpreter.h"
#include "far_jump.h"
#include "memory_space.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

// CellForge PPU reference interpreter for the PPE (PPC970FX) core.
//
// Semantics are transliterated from RPCS3's active interpreter
// (PPUInterpreter.cpp / PPUOpcodes.h). Field positions, flag arithmetic and FP
// behaviour (including the FPSCR "status-only" model and the float LUTs) match
// that code exactly. Documented divergences from RPCS3 (chosen for ISA
// conformance, noted in the roadmap):
//   - FP instructions with Rc write CR1 in ISA order
//     (CR1 = LT:FL, GT:FG, EQ:FE, SO:FU); RPCS3 packs those four bits
//     byte-wise little-endian.
//   - FCMPU/FCMPO also update the FPSCR FPCC field (as RPCS3 does; a
//     divergence from the ISA, kept for reference fidelity).
//   - FCTIW/FCTIWZ/FCTID/FCTIDZ use `std::nearbyint` for the round-nearest
//     forms; RPCS3 relies on the host MXCSR rounding mode.
//   - MFTB reads PpuState::timebase instead of the host clock.
//   - DIVW stores its result zero-extended (32-bit quotient); this mirrors an
//     RPCS3 quirk rather than the ISA's sign-extension.
//   - SC (system call) records `gpr[11]` in PpuState::syscall and halts; the
//     syscall table itself is out of scope for this milestone.
//
// Memory accesses fault the thread when the EA is outside main RAM (illegal).

namespace cellforge::ppu {
namespace {

using memory::MemorySpace;

// ---------------------------------------------------------------------------
// FP lookup tables (byte-for-byte from RPCS3 Common.h)
// ---------------------------------------------------------------------------

constexpr u32 ppu_fres_mantissas[128] = {
0x007f0000, 0x007d0800, 0x007b1800, 0x00793000, 0x00775000, 0x00757000, 0x0073a000, 0x0071e000,
0x00700000, 0x006e4000, 0x006ca000, 0x006ae000, 0x00694000, 0x00678000, 0x00660000, 0x00646000,
0x0062c000, 0x00614000, 0x005fc000, 0x005e4000, 0x005cc000, 0x005b4000, 0x0059c000, 0x00584000,
0x00570000, 0x00558000, 0x00540000, 0x0052c000, 0x00518000, 0x00500000, 0x004ec000, 0x004d8000,
0x004c0000, 0x004b0000, 0x00498000, 0x00488000, 0x00474000, 0x00460000, 0x0044c000, 0x00438000,
0x00428000, 0x00418000, 0x00400000, 0x003f0000, 0x003e0000, 0x003d0000, 0x003bc000, 0x003ac000,
0x00398000, 0x00388000, 0x00378000, 0x00368000, 0x00358000, 0x00348000, 0x00338000, 0x00328000,
0x00318000, 0x00308000, 0x002f8000, 0x002ec000, 0x002e0000, 0x002d0000, 0x002c0000, 0x002b0000,
0x002a0000, 0x00298000, 0x00288000, 0x00278000, 0x0026c000, 0x00260000, 0x00250000, 0x00244000,
0x00238000, 0x00228000, 0x00220000, 0x00210000, 0x00200000, 0x001f8000, 0x001e8000, 0x001e0000,
0x001d0000, 0x001c8000, 0x001b8000, 0x001b0000, 0x001a0000, 0x00198000, 0x00190000, 0x00180000,
0x00178000, 0x00168000, 0x00160000, 0x00158000, 0x00148000, 0x00140000, 0x00138000, 0x00128000,
0x00120000, 0x00118000, 0x00108000, 0x00100000, 0x000f8000, 0x000f0000, 0x000e0000, 0x000d8000,
0x000d0000, 0x000c8000, 0x000b8000, 0x000b0000, 0x000a8000, 0x000a0000, 0x00098000, 0x00090000,
0x00080000, 0x00078000, 0x00070000, 0x00068000, 0x00060000, 0x00058000, 0x00050000, 0x00048000,
0x00040000, 0x00038000, 0x00030000, 0x00028000, 0x00020000, 0x00018000, 0x00010000, 0x00000000,
};

constexpr u32 ppu_frsqrte_mantissas[16] = {
	0x000f1000u, 0x000d8000u, 0x000c0000u, 0x000a8000u,
	0x00098000u, 0x00088000u, 0x00080000u, 0x00070000u,
	0x00060000u, 0x0004c000u, 0x0003c000u, 0x00030000u,
	0x00020000u, 0x00018000u, 0x00010000u, 0x00008000u,
};

// Generated exactly like RPCS3's ppu_frqrte_lut constructor.
struct frsqrte_lut_t
{
	std::array<u32, 0x8000> data{};
	constexpr frsqrte_lut_t() noexcept
	{
		for (u64 i = 0; i < 0x8000; i++)
		{
			const u64 sign = i >> 14;
			const u64 expv = (i >> 3) & 0x7ff;
			const u64 exp = 0x3fe0'0000 - (((expv + 0x1c01) >> 1) << (52 - 32));

			if (expv == 0) // ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â±INF on zero/denormal
			{
				data[i] = static_cast<u32>(0x7ff0'0000 | (sign << 31));
			}
			else if (expv == 0x7ff)
			{
				data[i] = (i == (0x7ff << 3)) ? 0 : 0x7ff8'0000;
			}
			else if (sign)
			{
				data[i] = 0x7ff8'0000; // QNaN
			}
			else
			{
				const u64 idx = 8 ^ (i & 0xf);
				data[i] = static_cast<u32>(ppu_frsqrte_mantissas[idx] | exp);
			}
		}
	}
};

constexpr frsqrte_lut_t ppu_frqrte_lut;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

inline double bits_f64(u64 b)
{
	double d;
	std::memcpy(&d, &b, 8);
	return d;
}

inline u64 f64_bits(double d)
{
	u64 b;
	std::memcpy(&b, &d, 8);
	return b;
}

inline float bits_f32(u32 b)
{
	float f;
	std::memcpy(&f, &b, 4);
	return f;
}

inline u32 f32_bits(float f)
{
	u32 b;
	std::memcpy(&b, &f, 4);
	return b;
}

inline u64 dup32(u32 x)
{
	return u64{x} | (u64{x} << 32);
}

template <typename T>
bool ld_be(PpuState& s, u32 ea, T& out)
{
	if constexpr (sizeof(T) == 4)
	{
		// 32-bit loads are the only MMIO-aware width in the reference
		// (`__read_maybe_mmio32`, PPUThread.cpp:4931). See memory_space.h.
		//
		// Faults reuse `illegal`/`halted` exactly as the plain out-of-range path
		// below does: `PpuState` is not extended with a reason code, because every
		// field after `nia` is part of the JIT spill-image layout and a diagnostic
		// is not worth that. `AccessResult` carries the detail and is asserted on
		// directly in the memory tests.
		u32 v = 0;
		if (s.mem.read_u32(ea, v) != memory::AccessResult::ok)
		{
			s.illegal = true;
			s.memory_fault = true;
			s.illegal_pc = static_cast<u32>(s.nia);
			s.halted = true;
			return false;
		}
		out = v;
		return true;
	}
	else
	{
		// The local-store half of the RawSPU window is ordinary guest memory
		// upstream, so a byte/halfword/doubleword access inside it reads the
		// attached store; only the register half is 32-bit-only. Anything else
		// (RAM, the register half, an unbacked slot) falls through to the plain
		// path below.
		const u8* p = s.mem.window_cptr(ea, sizeof(T));
		if (p == nullptr)
		{
			if (!s.mem.valid(ea, sizeof(T)))
			{
				s.illegal = true;
				s.memory_fault = true;
				s.illegal_pc = static_cast<u32>(s.nia);
				s.halted = true;
				return false;
			}
			p = s.mem.cptr(ea);
		}
		u64 v = 0;
		for (u32 i = 0; i < sizeof(T); i++)
		{
			v = (v << 8) | p[i];
		}
		if constexpr (sizeof(T) == 1) out = static_cast<T>(v);
		if constexpr (sizeof(T) == 2) out = static_cast<T>(v);
		if constexpr (sizeof(T) == 4) out = static_cast<T>(v);
		if constexpr (sizeof(T) == 8) out = static_cast<T>(v);
		return true;
	}
}

template <typename T>
bool ld_le(PpuState& s, u32 ea, T& out)
{
	const u8* p = s.mem.window_cptr(ea, sizeof(T));
	if (p == nullptr)
	{
		if (!s.mem.valid(ea, sizeof(T)))
		{
			s.illegal = true;
			s.memory_fault = true;
			s.illegal_pc = static_cast<u32>(s.nia);
			s.halted = true;
			return false;
		}
		p = s.mem.cptr(ea);
	}
	u64 v = 0;
	for (u32 i = sizeof(T); i-- > 0;)
	{
		v = (v << 8) | p[i];
	}
	if constexpr (sizeof(T) == 1) out = static_cast<T>(v);
	if constexpr (sizeof(T) == 2) out = static_cast<T>(v);
	if constexpr (sizeof(T) == 4) out = static_cast<T>(v);
	if constexpr (sizeof(T) == 8) out = static_cast<T>(v);
	return true;
}

template <typename T>
bool st_be(PpuState& s, u32 ea, u64 v)
{
	if constexpr (sizeof(T) == 4)
	{
		// 32-bit stores are the only MMIO-aware width; see ld_be above.
		if (s.mem.write_u32(ea, static_cast<u32>(v)) != memory::AccessResult::ok)
		{
			s.illegal = true;
			s.memory_fault = true;
			s.illegal_pc = static_cast<u32>(s.nia);
			s.halted = true;
			return false;
		}
		return true;
	}
	else
	{
		// Same window rule as the load: the local-store half is memory, the
		// register half is not, so a non-32-bit store lands in the attached store
		// when one is mapped and faults otherwise.
		u8* p = s.mem.window_ptr(ea, sizeof(T));
		if (p == nullptr)
		{
			if (!s.mem.valid(ea, sizeof(T)))
			{
				s.illegal = true;
				s.memory_fault = true;
				s.illegal_pc = static_cast<u32>(s.nia);
				s.halted = true;
				return false;
			}
			p = s.mem.ptr(ea);
		}
		for (u32 i = 0; i < sizeof(T); i++)
		{
			p[i] = static_cast<u8>(v >> (8 * (sizeof(T) - 1 - i)));
		}
		return true;
	}
}

template <typename T>
bool st_le(PpuState& s, u32 ea, u64 v)
{
	u8* p = s.mem.window_ptr(ea, sizeof(T));
	if (p == nullptr)
	{
		if (!s.mem.valid(ea, sizeof(T)))
		{
			s.illegal = true;
			s.memory_fault = true;
			s.illegal_pc = static_cast<u32>(s.nia);
			s.halted = true;
			return false;
		}
		p = s.mem.ptr(ea);
	}
	for (u32 i = 0; i < sizeof(T); i++)
	{
		p[i] = static_cast<u8>(v >> (8 * i));
	}
	return true;
}

inline void ov_set(PpuState& s, bool v)
{
	s.xer_set_ov(v);
}

inline void cr_set(PpuState& s, u32 field, bool lt, bool gt, bool eq, bool so)
{
	s.cr_saturate_field(field, lt, gt, eq, so);
}

template <typename T>
inline void cr_cmp(PpuState& s, u32 field, T a, T b)
{
	cr_set(s, field, a < b, a > b, a == b, s.xer_so());
}

inline u64 add64_flags(u64 a, u64 b, bool* carry)
{
	const u64 result = a + b;
	if (carry)
	{
		*carry = result < a;
	}
	return result;
}

inline u64 add64_flags(u64 a, u64 b, bool c, bool* carry)
{
	const u64 r1 = a + b;
	const bool carry1 = r1 < a;
	const u64 r2 = r1 + (c ? 1 : 0);
	const bool carry2 = r2 < r1;
	if (carry)
	{
		*carry = carry1 || carry2;
	}
	return r2;
}

// Write a comparison result into the FPCC field and, when `cr_field` is valid
// (0..7), into that CR field. Flag order is ISA (lt, gt, eq, un).
inline void set_fpcc(PpuState& s, double a, double b, u32 cr_field = 8)
{
	bool lt = false, gt = false, eq = false, un = false;
	if (a != a || b != b)
	{
		un = true;
	}
	else
	{
		lt = a < b;
		gt = a > b;
		eq = a == b;
	}
	s.fpscr_set_fpcc(lt, gt, eq, un);
	if (cr_field != 8)
	{
		s.cr_saturate_from_fp(cr_field, lt, gt, eq, un);
	}
}

inline void fp_update_cr1(PpuState& s)
{
	s.cr_saturate_from_fp(1, s.fpscr_fl(), s.fpscr_fg(), s.fpscr_fe(), s.fpscr_fu());
}

// Round-nearest-even to s32 with x64 cvtsd2si-style saturation.
inline s32 fctiw_round(double v)
{
	if (v >= 2147483648.0)
	{
		return std::numeric_limits<s32>::max();
	}
	if (v != v)
	{
		return std::numeric_limits<s32>::min();
	}
	const double r = std::nearbyint(v);
	if (r < -2147483648.0)
	{
		return std::numeric_limits<s32>::min();
	}
	return static_cast<s32>(r);
}

inline s64 fctid_round(double v)
{
	if (v >= 9223372036854775808.0)
	{
		return std::numeric_limits<s64>::max();
	}
	if (v != v)
	{
		return std::numeric_limits<s64>::min();
	}
	const double r = std::nearbyint(v);
	if (r < -9223372036854775808.0)
	{
		return std::numeric_limits<s64>::min();
	}
	return static_cast<s64>(r);
}

// ---------------------------------------------------------------------------
// Integer / compare / CR / rotate
// ---------------------------------------------------------------------------

bool op_ADD(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	const u64 rd = ra + rb;
	s.gpr[op.rd] = rd;
	if (op.oe)
	{
		ov_set(s, (ra >> 63 == rb >> 63) && (ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_ADDE(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	bool carry;
	const u64 rd = add64_flags(ra, rb, s.xer_ca(), &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (ra >> 63 == rb >> 63) && (ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_ADDME(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra];
	bool carry;
	const u64 rd = add64_flags(ra, ~0ull, s.xer_ca(), &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (ra >> 63 == 1) && (ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_ADDZE(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra];
	bool carry;
	const u64 rd = add64_flags(ra, 0, s.xer_ca(), &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (ra >> 63 == 0) && (ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_SUBF(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	const u64 rd = rb - ra;
	s.gpr[op.rd] = rd;
	if (op.oe)
	{
		ov_set(s, (~ra >> 63 == rb >> 63) && (~ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_SUBFE(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	bool carry;
	const u64 rd = add64_flags(~ra, rb, s.xer_ca(), &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (~ra >> 63 == rb >> 63) && (~ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_SUBFME(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra];
	bool carry;
	const u64 rd = add64_flags(~ra, ~0ull, s.xer_ca(), &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (~ra >> 63 == 1) && (~ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_SUBFZE(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra];
	bool carry;
	const u64 rd = add64_flags(~ra, 0, s.xer_ca(), &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (~ra >> 63 == 0) && (~ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_ADDC(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	bool carry;
	const u64 rd = add64_flags(ra, rb, &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (ra >> 63 == rb >> 63) && (ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_SUBFC(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	bool carry;
	const u64 rd = add64_flags(~ra, rb, 1, &carry);
	s.gpr[op.rd] = rd;
	s.xer_set_ca(carry);
	if (op.oe)
	{
		ov_set(s, (~ra >> 63 == rb >> 63) && (~ra >> 63 != rd >> 63));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_NEG(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra];
	const u64 rd = 0 - ra;
	s.gpr[op.rd] = rd;
	if (op.oe)
	{
		ov_set(s, (ra >> 63 == 1) && (rd >> 63 != 1));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, rd, 0);
	}
	return true;
}

bool op_AND(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] & s.gpr[op.rb];
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_ANDC(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] & ~s.gpr[op.rb];
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_NAND(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = ~(s.gpr[op.rs] & s.gpr[op.rb]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_OR(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] | s.gpr[op.rb];
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_ORC(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] | ~s.gpr[op.rb];
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_NOR(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = ~(s.gpr[op.rs] | s.gpr[op.rb]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_XOR(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] ^ s.gpr[op.rb];
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_EQV(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = ~(s.gpr[op.rs] ^ s.gpr[op.rb]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SLW(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = static_cast<u32>(s.gpr[op.rs] << (s.gpr[op.rb] & 0x3f));
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SRW(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = (s.gpr[op.rs] & 0xffffffff) >> (s.gpr[op.rb] & 0x3f);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SRAW(PpuState& s, const PpuInstruction& op)
{
	const s32 rs = static_cast<s32>(s.gpr[op.rs]);
	const u8 shift = s.gpr[op.rb] & 63;
	if (shift > 31)
	{
		s.gpr[op.ra] = 0 - (rs < 0);
		s.xer_set_ca(rs < 0);
	}
	else
	{
		s.gpr[op.ra] = rs >> shift;
		s.xer_set_ca((rs < 0) && ((s.gpr[op.ra] << shift) != static_cast<u64>(rs)));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SLD(PpuState& s, const PpuInstruction& op)
{
	const u32 n = s.gpr[op.rb] & 0x7f;
	s.gpr[op.ra] = n & 0x40 ? 0 : s.gpr[op.rs] << n;
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SRD(PpuState& s, const PpuInstruction& op)
{
	const u32 n = s.gpr[op.rb] & 0x7f;
	s.gpr[op.ra] = n & 0x40 ? 0 : s.gpr[op.rs] >> n;
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SRAD(PpuState& s, const PpuInstruction& op)
{
	const s64 rs = s.gpr[op.rs];
	const u8 shift = s.gpr[op.rb] & 127;
	if (shift > 63)
	{
		s.gpr[op.ra] = 0 - (rs < 0);
		s.xer_set_ca(rs < 0);
	}
	else
	{
		s.gpr[op.ra] = rs >> shift;
		s.xer_set_ca((rs < 0) && ((s.gpr[op.ra] << shift) != static_cast<u64>(rs)));
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_CNTLZW(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = std::countl_zero(static_cast<u32>(s.gpr[op.rs]));
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_CNTLZD(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = std::countl_zero(s.gpr[op.rs]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_EXTSB(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = static_cast<s8>(s.gpr[op.rs]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_EXTSH(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = static_cast<s16>(s.gpr[op.rs]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_EXTSW(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = static_cast<s32>(s.gpr[op.rs]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_MULHW(PpuState& s, const PpuInstruction& op)
{
	const s64 product = static_cast<s64>(static_cast<s32>(s.gpr[op.ra])) * static_cast<s64>(static_cast<s32>(s.gpr[op.rb]));
	s.gpr[op.rd] = static_cast<u32>(static_cast<u64>(product) >> 32);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_MULHWU(PpuState& s, const PpuInstruction& op)
{
	const u64 product = static_cast<u64>(static_cast<u32>(s.gpr[op.ra])) * static_cast<u64>(static_cast<u32>(s.gpr[op.rb]));
	s.gpr[op.rd] = static_cast<u32>(product >> 32);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_MULHD(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.rd] = mulhs64(s.gpr[op.ra], s.gpr[op.rb]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_MULHDU(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.rd] = mulhu64(s.gpr[op.ra], s.gpr[op.rb]);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_MULLW(PpuState& s, const PpuInstruction& op)
{
	const s64 a = static_cast<s32>(s.gpr[op.ra]), b = static_cast<s32>(s.gpr[op.rb]);
	s.gpr[op.rd] = a * b;
	if (op.oe)
	{
		ov_set(s, s64(s.gpr[op.rd]) < INT32_MIN || s64(s.gpr[op.rd]) > INT32_MAX);
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_MULLD(PpuState& s, const PpuInstruction& op)
{
	const s64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	s.gpr[op.rd] = ra * rb;
	if (op.oe)
	{
		const s64 high = mulhs64(ra, rb);
		ov_set(s, high != s64(s.gpr[op.rd]) >> 63);
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_DIVW(PpuState& s, const PpuInstruction& op)
{
	const s32 ra = static_cast<s32>(s.gpr[op.ra]), rb = static_cast<s32>(s.gpr[op.rb]);
	const bool o = rb == 0 || (ra == INT32_MIN && rb == -1);
	s.gpr[op.rd] = o ? 0 : static_cast<u32>(ra / rb);
	if (op.oe)
	{
		ov_set(s, o);
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_DIVWU(PpuState& s, const PpuInstruction& op)
{
	const u32 ra = static_cast<u32>(s.gpr[op.ra]), rb = static_cast<u32>(s.gpr[op.rb]);
	s.gpr[op.rd] = rb == 0 ? 0 : ra / rb;
	if (op.oe)
	{
		ov_set(s, rb == 0);
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_DIVD(PpuState& s, const PpuInstruction& op)
{
	const s64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	const bool o = rb == 0 || (ra == INT64_MIN && rb == -1);
	s.gpr[op.rd] = o ? 0 : ra / rb;
	if (op.oe)
	{
		ov_set(s, o);
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_DIVDU(PpuState& s, const PpuInstruction& op)
{
	const u64 ra = s.gpr[op.ra], rb = s.gpr[op.rb];
	s.gpr[op.rd] = rb == 0 ? 0 : ra / rb;
	if (op.oe)
	{
		ov_set(s, rb == 0);
	}
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.rd], 0);
	}
	return true;
}

bool op_MULLI(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.rd] = static_cast<s64>(s.gpr[op.ra]) * op.simm16;
	return true;
}

bool op_SUBFIC(PpuState& s, const PpuInstruction& op)
{
	bool carry;
	const u64 r = add64_flags(~s.gpr[op.ra], static_cast<u64>(op.simm16), 1, &carry);
	s.gpr[op.rd] = r;
	s.xer_set_ca(carry);
	return true;
}

bool op_ADDIC(PpuState& s, const PpuInstruction& op)
{
	bool carry;
	const u64 r = add64_flags(s.gpr[op.ra], static_cast<u64>(op.simm16), &carry);
	s.gpr[op.rd] = r;
	s.xer_set_ca(carry);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, r, 0);
	}
	return true;
}

bool op_ADDI(PpuState& s, const PpuInstruction& op)
{
	if (op.ra)
	{
		s.gpr[op.rd] = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	}
	else
	{
		s.gpr[op.rd] = static_cast<u64>(op.simm16);
	}
	return true;
}

bool op_ADDIS(PpuState& s, const PpuInstruction& op)
{
	const u64 imm = static_cast<u64>(static_cast<s64>(op.simm16) << 16);
	s.gpr[op.rd] = op.ra ? s.gpr[op.ra] + imm : imm;
	return true;
}

bool op_CMP(PpuState& s, const PpuInstruction& op)
{
	if (op.l10)
	{
		cr_cmp<s64>(s, op.crfd, s.gpr[op.ra], s.gpr[op.rb]);
	}
	else
	{
		cr_cmp<s32>(s, op.crfd, static_cast<u32>(s.gpr[op.ra]), static_cast<u32>(s.gpr[op.rb]));
	}
	return true;
}

bool op_CMPL(PpuState& s, const PpuInstruction& op)
{
	if (op.l10)
	{
		cr_cmp<u64>(s, op.crfd, s.gpr[op.ra], s.gpr[op.rb]);
	}
	else
	{
		cr_cmp<u32>(s, op.crfd, static_cast<u32>(s.gpr[op.ra]), static_cast<u32>(s.gpr[op.rb]));
	}
	return true;
}

bool op_CMPI(PpuState& s, const PpuInstruction& op)
{
	if (op.l10)
	{
		cr_cmp<s64>(s, op.crfd, s.gpr[op.ra], static_cast<s64>(op.simm16));
	}
	else
	{
		cr_cmp<s32>(s, op.crfd, static_cast<u32>(s.gpr[op.ra]), static_cast<s32>(op.simm16));
	}
	return true;
}

bool op_CMPLI(PpuState& s, const PpuInstruction& op)
{
	if (op.l10)
	{
		cr_cmp<u64>(s, op.crfd, s.gpr[op.ra], op.uimm16);
	}
	else
	{
		cr_cmp<u32>(s, op.crfd, static_cast<u32>(s.gpr[op.ra]), static_cast<u32>(op.uimm16));
	}
	return true;
}

bool op_ORI(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] | op.uimm16;
	return true;
}

bool op_ORIS(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] | (op.uimm16 << 16);
	return true;
}

bool op_XORI(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] ^ op.uimm16;
	return true;
}

bool op_XORIS(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] ^ (op.uimm16 << 16);
	return true;
}

bool op_ANDI(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] & op.uimm16;
	cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	return true;
}

bool op_ANDIS(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = s.gpr[op.rs] & (op.uimm16 << 16);
	cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	return true;
}

bool op_RLWIMI(PpuState& s, const PpuInstruction& op)
{
	const u64 mask = mft_mask(32 + op.mb32, 32 + op.me32);
	s.gpr[op.ra] = (s.gpr[op.ra] & ~mask) | (dup32(rotl32(static_cast<u32>(s.gpr[op.rs]), op.sh32)) & mask);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLWINM(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = dup32(rotl32(static_cast<u32>(s.gpr[op.rs]), op.sh32)) & mft_mask(32 + op.mb32, 32 + op.me32);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLWNM(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = dup32(rotl32(static_cast<u32>(s.gpr[op.rs]), s.gpr[op.rb] & 0x1f)) & mft_mask(32 + op.mb32, 32 + op.me32);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLDICL(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = rotl64(s.gpr[op.rs], op.sh64) & (~0ull >> op.mbe);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLDICR(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = rotl64(s.gpr[op.rs], op.sh64) & (~0ull << (op.mbe ^ 63));
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLDIC(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = rotl64(s.gpr[op.rs], op.sh64) & mft_mask(op.mbe, op.sh64 ^ 63);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLDIMI(PpuState& s, const PpuInstruction& op)
{
	const u64 mask = mft_mask(op.mbe, op.sh64 ^ 63);
	s.gpr[op.ra] = (s.gpr[op.ra] & ~mask) | (rotl64(s.gpr[op.rs], op.sh64) & mask);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLDCL(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = rotl64(s.gpr[op.rs], s.gpr[op.rb] & 0x3f) & (~0ull >> op.mbe);
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_RLDCR(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.ra] = rotl64(s.gpr[op.rs], s.gpr[op.rb] & 0x3f) & (~0ull << (op.mbe ^ 63));
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SRAWI(PpuState& s, const PpuInstruction& op)
{
	const s32 rs = static_cast<u32>(s.gpr[op.rs]);
	s.gpr[op.ra] = rs >> op.sh32;
	s.xer_set_ca((rs < 0) && (static_cast<u32>(s.gpr[op.ra] << op.sh32) != static_cast<u32>(rs)));
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

bool op_SRADI(PpuState& s, const PpuInstruction& op)
{
	const s64 rs = s.gpr[op.rs];
	s.gpr[op.ra] = rs >> op.sh64;
	s.xer_set_ca((rs < 0) && ((s.gpr[op.ra] << op.sh64) != static_cast<u64>(rs)));
	if (op.rc0)
	{
		cr_cmp<s64>(s, 0, s.gpr[op.ra], 0);
	}
	return true;
}

// ---------------------------------------------------------------------------
// Branches and condition-register logic
// ---------------------------------------------------------------------------

bool op_B(PpuState& s, const PpuInstruction& op)
{
	const u64 link = s.nia + 4;
	s.nia = static_cast<u32>((op.aa ? 0 : s.nia) + static_cast<u64>(op.li));
	if (op.lk)
	{
		s.lr = link;
	}
	return false;
}

bool op_BC(PpuState& s, const PpuInstruction& op)
{
	const bool bo0 = (op.bo & 0x10) != 0;
	const bool bo1 = (op.bo & 0x08) != 0;
	const bool bo2 = (op.bo & 0x04) != 0;
	const bool bo3 = (op.bo & 0x02) != 0;

	if (!bo2)
	{
		s.ctr -= 1;
	}
	const u64 link = s.nia + 4;
	if (op.lk)
	{
		s.lr = link;
	}

	const bool ctr_ok = bo2 || ((s.ctr != 0) != bo3);
	const bool cond_ok = bo0 || (s.cr_bit(op.bi) != (bo1 != true));

	const u64 base = op.aa ? 0 : s.nia;
	if (ctr_ok && cond_ok)
	{
		s.nia = base + static_cast<u64>(op.bd);
	}
	else
	{
		s.nia = link;
	}
	return false;
}

bool op_BCLR(PpuState& s, const PpuInstruction& op)
{
	const bool bo0 = (op.bo & 0x10) != 0;
	const bool bo1 = (op.bo & 0x08) != 0;
	const bool bo2 = (op.bo & 0x04) != 0;
	const bool bo3 = (op.bo & 0x02) != 0;

	if (!bo2)
	{
		s.ctr -= 1;
	}

	// Capture LR before BCLRL overwrites it with the link.
	const u64 target = static_cast<u32>(s.lr) & ~3ull;
	const u64 link = s.nia + 4;
	if (op.lk)
	{
		s.lr = link;
	}

	const bool ctr_ok = bo2 || ((s.ctr != 0) != bo3);
	const bool cond_ok = bo0 || (s.cr_bit(op.bi) != (bo1 != true));

	if (ctr_ok && cond_ok)
	{
		s.nia = target;
	}
	else
	{
		s.nia = link;
	}
	return false;
}

bool op_BCCTR(PpuState& s, const PpuInstruction& op)
{
	const bool take = (op.bo & 0x10) != 0 || s.cr_bit(op.bi) == ((op.bo & 0x08) != 0);
	const u64 link = s.nia + 4;
	if (op.lk)
	{
		s.lr = link;
	}
	s.nia = take ? (static_cast<u32>(s.ctr) & ~3ull) : link;
	return false;
}

bool op_MCRF(PpuState& s, const PpuInstruction& op)
{
	const u32 v = s.cr_field(op.crfs);
	s.cr = (s.cr & ~(0xfull << (28 - 4 * op.crfd))) | (v << (28 - 4 * op.crfd));
	return true;
}

bool op_CROR(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, s.cr_bit(op.crba) || s.cr_bit(op.crbb));
	return true;
}

bool op_CRORC(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, s.cr_bit(op.crba) || !s.cr_bit(op.crbb));
	return true;
}

bool op_CRNOR(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, !(s.cr_bit(op.crba) || s.cr_bit(op.crbb)));
	return true;
}

bool op_CRAND(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, s.cr_bit(op.crba) && s.cr_bit(op.crbb));
	return true;
}

bool op_CRANDC(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, s.cr_bit(op.crba) && !s.cr_bit(op.crbb));
	return true;
}

bool op_CRXOR(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, s.cr_bit(op.crba) != s.cr_bit(op.crbb));
	return true;
}

bool op_CRNAND(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, !(s.cr_bit(op.crba) && s.cr_bit(op.crbb)));
	return true;
}

bool op_CREQV(PpuState& s, const PpuInstruction& op)
{
	s.cr_set_bit(op.crbd, s.cr_bit(op.crba) == s.cr_bit(op.crbb));
	return true;
}

// ---------------------------------------------------------------------------
// Trap / system
// ---------------------------------------------------------------------------

bool trap_common(PpuState& s, u64 a, u64 b, u32 to, bool is_32)
{
	bool lt = false;
	bool gt = false;
	bool eq = false;
	bool ult = false;
	bool ugt = false;
	if (is_32)
	{
		const s32 sa = static_cast<s32>(static_cast<u32>(a));
		const s32 sb = static_cast<s32>(static_cast<u32>(b));
		const u32 ua = static_cast<u32>(a);
		const u32 ub = static_cast<u32>(b);
		lt = (to & 0x10) && sa < sb;
		gt = (to & 0x08) && sa > sb;
		eq = (to & 0x04) && ua == ub;
		ult = (to & 0x02) && ua < ub;
		ugt = (to & 0x01) && ua > ub;
	}
	else
	{
		const s64 sa = static_cast<s64>(a);
		const s64 sb = static_cast<s64>(b);
		lt = (to & 0x10) && sa < sb;
		gt = (to & 0x08) && sa > sb;
		eq = (to & 0x04) && a == b;
		ult = (to & 0x02) && a < b;
		ugt = (to & 0x01) && a > b;
	}
	if (lt || gt || eq || ult || ugt)
	{
		s.trap = true;
		s.halted = true;
		return false;
	}
	return true;
}

bool op_TW(PpuState& s, const PpuInstruction& op)
{
	const u64 b = (op.raw >> 26) == 0x03 ? static_cast<u64>(op.simm16) : static_cast<u32>(s.gpr[op.rb]);
	return trap_common(s, static_cast<u32>(s.gpr[op.ra]), b, op.bo, true);
}

bool op_TD(PpuState& s, const PpuInstruction& op)
{
	const u64 b = (op.raw >> 26) == 0x02 ? static_cast<u64>(op.simm16) : s.gpr[op.rb];
	return trap_common(s, s.gpr[op.ra], b, op.bo, false);
}

bool op_SC(PpuState& s, const PpuInstruction& op)
{
	const u32 prim = op.raw >> 26;
	if (prim != 0x11 || op.lev != 0)
	{
		s.illegal = true;
		s.illegal_pc = static_cast<u32>(s.nia);
	}
	s.syscall = s.gpr[11];
	s.halted = true;
	return false;
}

bool op_NOOP(PpuState&, const PpuInstruction&)
{
	return true;
}

// ---------------------------------------------------------------------------
// SPR / CR moves
// ---------------------------------------------------------------------------

bool op_MFSPR(PpuState& s, const PpuInstruction& op)
{
	const u32 n = (op.spr >> 5) | ((op.spr & 0x1f) << 5);
	switch (n)
	{
	case 0x001:
		s.gpr[op.rd] = s.xer;
		break;
	case 0x008:
		s.gpr[op.rd] = s.lr;
		break;
	case 0x009:
		s.gpr[op.rd] = s.ctr;
		break;
	case 0x100:
		s.gpr[op.rd] = s.vrsave;
		break;
	// `mfspr rd, 268/269` is `mftb`/`mftbu` by another encoding; the reference
	// reads the time base for both (`PPUInterpreter.cpp:4795-4796`).
	case 0x10c:
		s.gpr[op.rd] = static_cast<u32>(s.timebase);
		break;
	case 0x10d:
		s.gpr[op.rd] = s.timebase >> 32;
		break;
	default:
		s.illegal = true;
		s.illegal_pc = static_cast<u32>(s.nia);
		s.halted = true;
		break;
	}
	return true;
}

bool op_MTSPR(PpuState& s, const PpuInstruction& op)
{
	const u32 n = (op.spr >> 5) | ((op.spr & 0x1f) << 5);
	switch (n)
	{
	case 0x001:
		s.xer = static_cast<u32>(s.gpr[op.rs]);
		break;
	case 0x008:
		s.lr = s.gpr[op.rs];
		break;
	case 0x009:
		s.ctr = s.gpr[op.rs];
		break;
	case 0x100:
		s.vrsave = static_cast<u32>(s.gpr[op.rs]);
		break;
	default:
		s.illegal = true;
		s.illegal_pc = static_cast<u32>(s.nia);
		s.halted = true;
		break;
	}
	return true;
}

bool op_MFTB(PpuState& s, const PpuInstruction& op)
{
	const u32 n = (op.spr >> 5) | ((op.spr & 0x1f) << 5);
	switch (n)
	{
	case 0x10c:
		s.gpr[op.rd] = static_cast<u32>(s.timebase);
		break;
	case 0x10d:
		s.gpr[op.rd] = s.timebase >> 32;
		break;
	default:
		s.illegal = true;
		s.illegal_pc = static_cast<u32>(s.nia);
		s.halted = true;
		break;
	}
	return true;
}

bool op_MFCR(PpuState& s, const PpuInstruction& op)
{
	s.gpr[op.rd] = s.cr;
	return true;
}

bool op_MFOCRF(PpuState& s, const PpuInstruction& op)
{
	const u32 n = std::countl_zero(op.crm) & 7;
	const u32 shift = 28 - 4 * n;
	s.gpr[op.rd] = s.cr & (0xfull << shift);
	return true;
}

bool op_MTOCRF(PpuState& s, const PpuInstruction& op)
{
	const u64 v = s.gpr[op.rs];
	for (u32 n = 0; n < 8; n++)
	{
		if (op.crm & (128 >> n))
		{
			const u32 shift = 28 - 4 * n;
			s.cr = (s.cr & ~(0xfull << shift)) | (static_cast<u32>((v >> (28 - 4 * n)) & 0xf) << shift);
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// Loads / stores
// ---------------------------------------------------------------------------

bool op_LWZ(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LWZU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LBZ(PpuState& s, const PpuInstruction& op)
{
	u8 v;
	if (!ld_be<u8>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LBZU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	u8 v;
	if (!ld_be<u8>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STW(PpuState& s, const PpuInstruction& op)
{
	const u32 ea =
	    static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16));
	return st_be<u32>(s, ea, s.gpr[op.rs]);
}

bool op_STWU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	if (!st_be<u32>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STB(PpuState& s, const PpuInstruction& op)
{
	return st_be<u8>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), s.gpr[op.rs]);
}

bool op_LMW(PpuState& s, const PpuInstruction& op)
{
	u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16));
	for (u32 reg = op.rd; reg < 32; ++reg, addr += 4)
	{
		u32 v;
		if (!ld_be<u32>(s, addr, v))
		{
			return false;
		}
		s.gpr[reg] = v;
	}
	return true;
}

bool op_STMW(PpuState& s, const PpuInstruction& op)
{
	u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16));
	for (u32 reg = op.rs; reg < 32; ++reg, addr += 4)
	{
		if (!st_be<u32>(s, addr, s.gpr[reg]))
		{
			return false;
		}
	}
	return true;
}

bool op_STBU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	if (!st_be<u8>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LHZ(PpuState& s, const PpuInstruction& op)
{
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LHZU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LHA(PpuState& s, const PpuInstruction& op)
{
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s16>(v);
	return true;
}

bool op_LHAU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s16>(v);
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STH(PpuState& s, const PpuInstruction& op)
{
	return st_be<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), s.gpr[op.rs]);
}

bool op_STHU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	if (!st_be<u16>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LWZX(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LWZUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LBZX(PpuState& s, const PpuInstruction& op)
{
	u8 v;
	if (!ld_be<u8>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LBZUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u8 v;
	if (!ld_be<u8>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STWX(PpuState& s, const PpuInstruction& op)
{
	return st_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_STWUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	if (!st_be<u32>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STBX(PpuState& s, const PpuInstruction& op)
{
	return st_be<u8>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_STBUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	if (!st_be<u8>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LHZX(PpuState& s, const PpuInstruction& op)
{
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LHZUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LHAX(PpuState& s, const PpuInstruction& op)
{
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s16>(v);
	return true;
}

bool op_LHAUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u16 v;
	if (!ld_be<u16>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s16>(v);
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STHX(PpuState& s, const PpuInstruction& op)
{
	return st_be<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_STHUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	if (!st_be<u16>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LDX(PpuState& s, const PpuInstruction& op)
{
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LDUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LWAX(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s32>(v);
	return true;
}

bool op_LWAUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s32>(v);
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STDX(PpuState& s, const PpuInstruction& op)
{
	return st_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_STDUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	if (!st_be<u64>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LD(PpuState& s, const PpuInstruction& op)
{
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.ds)), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LDU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.ds);
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LWA(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.ds)), v))
	{
		return false;
	}
	s.gpr[op.rd] = static_cast<s32>(v);
	return true;
}

bool op_STD(PpuState& s, const PpuInstruction& op)
{
	return st_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.ds)), s.gpr[op.rs]);
}

bool op_STDU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.ds);
	if (!st_be<u64>(s, static_cast<u32>(addr), s.gpr[op.rs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

// The four reservation opcodes are the only memory instructions the reference
// requires to be aligned: `ppu_load_acquire_reservation` and
// `ppu_store_reservation` throw on `addr % sizeof(T)` (`PPUThread.cpp:3397,3543`)
// while every ordinary load/store accepts an unaligned address. Modelled as an
// alignment fault -- the `illegal`/`halted` path used for the other upstream
// throws -- and *below* the reservation effect, so a faulted `lwarx` leaves no
// reservation behind.
bool atomic_aligned(PpuState& s, u32 ea, u32 size)
{
	if (ea % size == 0)
	{
		return true;
	}
	s.illegal = true;
	s.memory_fault = true;
	s.illegal_pc = static_cast<u32>(s.nia);
	s.halted = true;
	return false;
}

bool op_LWARX(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	if (!atomic_aligned(s, ea, 4))
	{
		return false;
	}
	u32 v;
	if (!ld_be<u32>(s, ea, v))
	{
		return false;
	}
	s.mem.reserve(ea);
	s.gpr[op.rd] = v;
	return true;
}

bool op_LDARX(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	if (!atomic_aligned(s, ea, 8))
	{
		return false;
	}
	u64 v;
	if (!ld_be<u64>(s, ea, v))
	{
		return false;
	}
	s.mem.reserve(ea);
	s.gpr[op.rd] = v;
	return true;
}

bool op_STWCX(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	if (!atomic_aligned(s, ea, 4))
	{
		return false;
	}
	const bool ok = s.mem.reservation_valid() && (ea & ~0x7full) == s.mem.reservation_ea() && s.mem.reservation_matches();
	if (ok && !st_be<u32>(s, ea, s.gpr[op.rs]))
	{
		return false;
	}
	s.mem.reservation_clear();
	cr_set(s, 0, false, false, ok, s.xer_so());
	return true;
}

bool op_STDCX(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	if (!atomic_aligned(s, ea, 8))
	{
		return false;
	}
	const bool ok = s.mem.reservation_valid() && (ea & ~0x7full) == s.mem.reservation_ea() && s.mem.reservation_matches();
	if (ok && !st_be<u64>(s, ea, s.gpr[op.rs]))
	{
		return false;
	}
	s.mem.reservation_clear();
	cr_set(s, 0, false, false, ok, s.xer_so());
	return true;
}

bool op_LWBRX(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_le<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LHBRX(PpuState& s, const PpuInstruction& op)
{
	u16 v;
	if (!ld_le<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_LDBRX(PpuState& s, const PpuInstruction& op)
{
	u64 v;
	if (!ld_le<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.gpr[op.rd] = v;
	return true;
}

bool op_STWBRX(PpuState& s, const PpuInstruction& op)
{
	return st_le<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_STHBRX(PpuState& s, const PpuInstruction& op)
{
	return st_le<u16>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_STDBRX(PpuState& s, const PpuInstruction& op)
{
	return st_le<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.gpr[op.rs]);
}

bool op_LSWX(PpuState& s, const PpuInstruction& op)
{
	u64 addr = (op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb];
	u32 count = s.xer_cnt() & 0x7f;
	u32 reg = op.rd;
	for (; count >= 4; count -= 4, addr += 4, reg = (reg + 1) & 31)
	{
		u32 v;
		if (!ld_be<u32>(s, static_cast<u32>(addr), v))
		{
			return false;
		}
		s.gpr[reg] = v;
	}
	if (count)
	{
		u32 value = 0;
		for (u32 byte = 0; byte < count; byte++)
		{
			u8 bv;
			if (!ld_be<u8>(s, static_cast<u32>(addr + byte), bv))
			{
				return false;
			}
			value |= u32{bv} << ((3 ^ byte) * 8);
		}
		s.gpr[reg] = value;
	}
	return true;
}

bool op_STSWX(PpuState& s, const PpuInstruction& op)
{
	u64 addr = (op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb];
	u32 count = s.xer_cnt() & 0x7f;
	u32 reg = op.rs;
	for (; count >= 4; count -= 4, addr += 4, reg = (reg + 1) & 31)
	{
		if (!st_be<u32>(s, static_cast<u32>(addr), s.gpr[reg]))
		{
			return false;
		}
	}
	if (count)
	{
		const u32 value = static_cast<u32>(s.gpr[reg]);
		for (u32 byte = 0; byte < count; byte++)
		{
			if (!st_be<u8>(s, static_cast<u32>(addr + byte), (value >> ((3 ^ byte) * 8)) & 0xff))
			{
				return false;
			}
		}
	}
	return true;
}

bool op_LSWI(PpuState& s, const PpuInstruction& op)
{
	u64 addr = op.ra ? s.gpr[op.ra] : 0;
	u64 n = op.rb ? op.rb : 32;
	u8 reg = static_cast<u8>(op.rd);
	while (n > 0)
	{
		if (n > 3)
		{
			u32 v;
			if (!ld_be<u32>(s, static_cast<u32>(addr), v))
			{
				return false;
			}
			s.gpr[reg] = v;
			addr += 4;
			n -= 4;
		}
		else
		{
			u32 buf = 0;
			u32 i = 3;
			while (n > 0)
			{
				n -= 1;
				u8 bv;
				if (!ld_be<u8>(s, static_cast<u32>(addr), bv))
				{
					return false;
				}
				buf |= u32{bv} << (i * 8);
				addr++;
				i--;
			}
			s.gpr[reg] = buf;
		}
		reg = (reg + 1) % 32;
	}
	return true;
}

bool op_STSWI(PpuState& s, const PpuInstruction& op)
{
	u64 addr = op.ra ? s.gpr[op.ra] : 0;
	u64 n = op.rb ? op.rb : 32;
	u8 reg = static_cast<u8>(op.rd);
	while (n > 0)
	{
		if (n > 3)
		{
			if (!st_be<u32>(s, static_cast<u32>(addr), s.gpr[reg]))
			{
				return false;
			}
			addr += 4;
			n -= 4;
		}
		else
		{
			const u32 value = static_cast<u32>(s.gpr[reg]);
			for (u32 i = 0; i < n; i++)
			{
				if (!st_be<u8>(s, static_cast<u32>(addr + i), (value >> ((3 - i) * 8)) & 0xff))
				{
					return false;
				}
			}
			addr += n;
			n = 0;
		}
		reg = (reg + 1) % 32;
	}
	return true;
}

// ---------------------------------------------------------------------------
// FP loads / stores
// ---------------------------------------------------------------------------

bool op_LFS(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), v))
	{
		return false;
	}
	s.fpr[op.frd] = f64_bits(static_cast<double>(bits_f32(v)));
	return true;
}

bool op_LFSU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.fpr[op.frd] = f64_bits(static_cast<double>(bits_f32(v)));
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LFD(PpuState& s, const PpuInstruction& op)
{
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), v))
	{
		return false;
	}
	s.fpr[op.frd] = v;
	return true;
}

bool op_LFDU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.fpr[op.frd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STFS(PpuState& s, const PpuInstruction& op)
{
	const double v = bits_f64(s.fpr[op.frs]);
	return st_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), f32_bits(static_cast<float>(v)));
}

bool op_STFSU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	const double v = bits_f64(s.fpr[op.frs]);
	if (!st_be<u32>(s, static_cast<u32>(addr), f32_bits(static_cast<float>(v))))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STFD(PpuState& s, const PpuInstruction& op)
{
	return st_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + static_cast<u64>(op.simm16)), s.fpr[op.frs]);
}

bool op_STFDU(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + static_cast<u64>(op.simm16);
	if (!st_be<u64>(s, static_cast<u32>(addr), s.fpr[op.frs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LFSX(PpuState& s, const PpuInstruction& op)
{
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.fpr[op.frd] = f64_bits(static_cast<double>(bits_f32(v)));
	return true;
}

bool op_LFSUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u32 v;
	if (!ld_be<u32>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.fpr[op.frd] = f64_bits(static_cast<double>(bits_f32(v)));
	s.gpr[op.ra] = addr;
	return true;
}

bool op_LFDX(PpuState& s, const PpuInstruction& op)
{
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), v))
	{
		return false;
	}
	s.fpr[op.frd] = v;
	return true;
}

bool op_LFDUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	u64 v;
	if (!ld_be<u64>(s, static_cast<u32>(addr), v))
	{
		return false;
	}
	s.fpr[op.frd] = v;
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STFSX(PpuState& s, const PpuInstruction& op)
{
	const double v = bits_f64(s.fpr[op.frs]);
	return st_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), f32_bits(static_cast<float>(v)));
}

bool op_STFSUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	const double v = bits_f64(s.fpr[op.frs]);
	if (!st_be<u32>(s, static_cast<u32>(addr), f32_bits(static_cast<float>(v))))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STFDX(PpuState& s, const PpuInstruction& op)
{
	return st_be<u64>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), s.fpr[op.frs]);
}

bool op_STFDUX(PpuState& s, const PpuInstruction& op)
{
	const u64 addr = s.gpr[op.ra] + s.gpr[op.rb];
	if (!st_be<u64>(s, static_cast<u32>(addr), s.fpr[op.frs]))
	{
		return false;
	}
	s.gpr[op.ra] = addr;
	return true;
}

bool op_STFIWX(PpuState& s, const PpuInstruction& op)
{
	return st_be<u32>(s, static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]), static_cast<u32>(s.fpr[op.frs]));
}

// ---------------------------------------------------------------------------
// FP arithmetic
// ---------------------------------------------------------------------------

bool op_FADD(PpuState& s, const PpuInstruction& op)
{
	const double r = bits_f64(s.fpr[op.fra]) + bits_f64(s.fpr[op.frb]);
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FADDS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(bits_f64(s.fpr[op.fra]) + bits_f64(s.fpr[op.frb])));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FSUB(PpuState& s, const PpuInstruction& op)
{
	const double r = bits_f64(s.fpr[op.fra]) - bits_f64(s.fpr[op.frb]);
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FSUBS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(bits_f64(s.fpr[op.fra]) - bits_f64(s.fpr[op.frb])));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMUL(PpuState& s, const PpuInstruction& op)
{
	const double r = bits_f64(s.fpr[op.fra]) * bits_f64(s.fpr[op.frc]);
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMULS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(bits_f64(s.fpr[op.fra]) * bits_f64(s.fpr[op.frc])));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FDIV(PpuState& s, const PpuInstruction& op)
{
	const double r = bits_f64(s.fpr[op.fra]) / bits_f64(s.fpr[op.frb]);
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FDIVS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(bits_f64(s.fpr[op.fra]) / bits_f64(s.fpr[op.frb])));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FSQRT(PpuState& s, const PpuInstruction& op)
{
	const double r = std::sqrt(bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FSQRTS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(std::sqrt(bits_f64(s.fpr[op.frb]))));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMADD(PpuState& s, const PpuInstruction& op)
{
	const double r = std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMADDS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), bits_f64(s.fpr[op.frb]))));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMSUB(PpuState& s, const PpuInstruction& op)
{
	const double r = std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), -bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMSUBS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), -bits_f64(s.fpr[op.frb]))));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FNMSUB(PpuState& s, const PpuInstruction& op)
{
	const double r = -std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), -bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FNMSUBS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(-std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), -bits_f64(s.fpr[op.frb]))));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FNMADD(PpuState& s, const PpuInstruction& op)
{
	const double r = -std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FNMADDS(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(-std::fma(bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frc]), bits_f64(s.fpr[op.frb]))));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FSEL(PpuState& s, const PpuInstruction& op)
{
	s.fpr[op.frd] = bits_f64(s.fpr[op.fra]) >= 0.0 ? s.fpr[op.frc] : s.fpr[op.frb];
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FRES(PpuState& s, const PpuInstruction& op)
{
	const double a = bits_f64(s.fpr[op.frb]);
	const u64 b = s.fpr[op.frb];
	const u64 e = (b >> 52) & 0x7ff;
	const u64 i = (b >> 45) & 0x7f;
	const u64 r = e >= (0x3ff + 0x80) ? 0 : ((0x7ff - 2 - static_cast<u64>(e)) << 52) | (u64{ppu_fres_mantissas[i]} << (32 - 3));
	const double result = static_cast<double>(static_cast<float>(bits_f64((a == a ? (b & 0x8000'0000'0000'0000ull) | r : (0x8'0000'0000'0000ull | b)))));
	s.fpr[op.frd] = f64_bits(result);
	set_fpcc(s, result, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FRSQRTE(PpuState& s, const PpuInstruction& op)
{
	const u64 b = s.fpr[op.frb];
	const double r = bits_f64(u64{ppu_frqrte_lut.data[b >> 49]} << 32);
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FRSP(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<float>(bits_f64(s.fpr[op.frb])));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FMR(PpuState& s, const PpuInstruction& op)
{
	s.fpr[op.frd] = s.fpr[op.frb];
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FNEG(PpuState& s, const PpuInstruction& op)
{
	const double r = -bits_f64(s.fpr[op.frb]);
	s.fpr[op.frd] = f64_bits(r);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FABS(PpuState& s, const PpuInstruction& op)
{
	const double r = std::fabs(bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FNABS(PpuState& s, const PpuInstruction& op)
{
	const double r = -std::fabs(bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FCMPU(PpuState& s, const PpuInstruction& op)
{
	set_fpcc(s, bits_f64(s.fpr[op.fra]), bits_f64(s.fpr[op.frb]), op.crfd);
	return true;
}

bool op_MFFS(PpuState& s, const PpuInstruction& op)
{
	const u64 v = u64{s.fpscr_fl()} << 15 | u64{s.fpscr_fg()} << 14 | u64{s.fpscr_fe()} << 13 | u64{s.fpscr_fu()} << 12;
	s.fpr[op.frd] = v;
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_MTFSF(PpuState& s, const PpuInstruction& op)
{
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_MTFSB0(PpuState& s, const PpuInstruction& op)
{
	const u32 bit = op.crbd;
	if (bit >= 16 && bit <= 19)
	{
		s.fpscr = s.fpscr & ~(1u << bit);
	}
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_MTFSB1(PpuState& s, const PpuInstruction& op)
{
	const u32 bit = op.crbd;
	if (bit >= 16 && bit <= 19)
	{
		s.fpscr = s.fpscr | (1u << bit);
	}
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_MTFSFI(PpuState& s, const PpuInstruction& op)
{
	if (op.crfd == 4)
	{
		s.fpscr = (s.fpscr & ~(0xfull << 16)) | ((op.iu & 0xf) << 16);
	}
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_MCRFS(PpuState& s, const PpuInstruction& op)
{
	if (op.crfs == 4)
	{
		s.cr_saturate_from_fp(op.crfd, s.fpscr_fl(), s.fpscr_fg(), s.fpscr_fe(), s.fpscr_fu());
	}
	return true;
}

bool op_FCTIW(PpuState& s, const PpuInstruction& op)
{
	const s64 r = fctiw_round(bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(static_cast<double>(r));
	set_fpcc(s, 0.0, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FCTIWZ(PpuState& s, const PpuInstruction& op)
{
	const double v = bits_f64(s.fpr[op.frb]);
	s32 r;
	if (v >= 2147483648.0)
	{
		r = std::numeric_limits<s32>::max();
	}
	else if (v != v)
	{
		r = std::numeric_limits<s32>::min();
	}
	else
	{
		const double trunc = v < 0 ? std::ceil(v) : std::floor(v);
		r = trunc < -2147483648.0 ? std::numeric_limits<s32>::min() : static_cast<s32>(trunc);
	}
	s.fpr[op.frd] = f64_bits(static_cast<double>(r));
	set_fpcc(s, 0.0, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FCTID(PpuState& s, const PpuInstruction& op)
{
	const s64 r = fctid_round(bits_f64(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(static_cast<double>(r));
	set_fpcc(s, 0.0, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FCTIDZ(PpuState& s, const PpuInstruction& op)
{
	const double v = bits_f64(s.fpr[op.frb]);
	s64 r;
	if (v >= 9223372036854775808.0)
	{
		r = std::numeric_limits<s64>::max();
	}
	else if (v != v)
	{
		r = std::numeric_limits<s64>::min();
	}
	else
	{
		const double trunc = v < 0 ? std::ceil(v) : std::floor(v);
		r = trunc < -9223372036854775808.0 ? std::numeric_limits<s64>::min() : static_cast<s64>(trunc);
	}
	s.fpr[op.frd] = f64_bits(static_cast<double>(r));
	set_fpcc(s, 0.0, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

bool op_FCFID(PpuState& s, const PpuInstruction& op)
{
	const double r = static_cast<double>(static_cast<s64>(s.fpr[op.frb]));
	s.fpr[op.frd] = f64_bits(r);
	set_fpcc(s, r, 0.0);
	if (op.rc0)
	{
		fp_update_cr1(s);
	}
	return true;
}

// ---------------------------------------------------------------------------
// Cache / sync
// ---------------------------------------------------------------------------

bool op_SYNC(PpuState&, const PpuInstruction&)
{
	return true;
}

bool op_DC(PpuState&, const PpuInstruction&)
{
	return true;
}

// DCBZ zeroes the 128-byte data cache line containing the effective address
// (PPC970FX data block size). Faults the thread when the line is not fully
// inside main RAM.
bool op_DCBZ(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	const u32 line = ea & ~0x7full;
	if (!s.mem.valid(line, 128))
	{
		s.illegal = true;
		s.memory_fault = true;
		s.illegal_pc = static_cast<u32>(s.nia);
		s.halted = true;
		return false;
	}
	std::memset(s.mem.ptr(line), 0, 128);
	return true;
}

bool op_VXOR(PpuState& s, const PpuInstruction& op)
{
	s.vr[op.rd][0] = s.vr[op.ra][0] ^ s.vr[op.rb][0];
	s.vr[op.rd][1] = s.vr[op.ra][1] ^ s.vr[op.rb][1];
	return true;
}

bool op_VOR(PpuState& s, const PpuInstruction& op)
{
	s.vr[op.rd][0] = s.vr[op.ra][0] | s.vr[op.rb][0];
	s.vr[op.rd][1] = s.vr[op.ra][1] | s.vr[op.rb][1];
	return true;
}

bool op_VSPLTISW(PpuState& s, const PpuInstruction& op)
{
	s32 imm = static_cast<s32>(op.ra & 0x1f);
	if ((imm & 0x10) != 0)
	{
		imm -= 0x20;
	}
	const u32 word = static_cast<u32>(imm);
	const u64 pair = (u64{word} << 32) | word;
	s.vr[op.rd][0] = pair;
	s.vr[op.rd][1] = pair;
	return true;
}

bool op_VCFSX(PpuState& s, const PpuInstruction& op)
{
	const std::array<u64, 2> src = s.vr[op.rb];
	const u32 words[4] = {static_cast<u32>(src[0] >> 32), static_cast<u32>(src[0]),
	                      static_cast<u32>(src[1] >> 32), static_cast<u32>(src[1])};
	const int uim = static_cast<int>(op.ra & 0x1f);
	u32 lanes[4] = {};
	for (int i = 0; i < 4; ++i)
	{
		const float value =
		    std::ldexp(static_cast<float>(static_cast<s32>(words[i])), -uim);
		lanes[i] = f32_bits(value);
	}
	s.vr[op.rd][0] = (u64{lanes[0]} << 32) | lanes[1];
	s.vr[op.rd][1] = (u64{lanes[2]} << 32) | lanes[3];
	return true;
}

bool op_VSLDOI(PpuState& s, const PpuInstruction& op)
{
	const u32 shift = (op.raw >> 6) & 0xf;
	u8 bytes[32] = {};
	const std::array<u64, 2> a = s.vr[op.ra];
	const std::array<u64, 2> b = s.vr[op.rb];
	for (int half = 0; half < 2; ++half)
	{
		for (int i = 0; i < 8; ++i)
		{
			bytes[half * 8 + i] = static_cast<u8>(a[half] >> (56 - i * 8));
			bytes[16 + half * 8 + i] = static_cast<u8>(b[half] >> (56 - i * 8));
		}
	}
	u64 lo = 0;
	u64 hi = 0;
	for (int i = 0; i < 8; ++i)
	{
		hi = (hi << 8) | bytes[shift + i];
		lo = (lo << 8) | bytes[shift + 8 + i];
	}
	s.vr[op.rd][0] = hi;
	s.vr[op.rd][1] = lo;
	return true;
}

std::array<u32, 4> vr_words(const std::array<u64, 2>& v)
{
	return {static_cast<u32>(v[0] >> 32), static_cast<u32>(v[0]),
	        static_cast<u32>(v[1] >> 32), static_cast<u32>(v[1])};
}

std::array<u64, 2> vr_from_words(const std::array<u32, 4>& w)
{
	return {(u64{w[0]} << 32) | w[1], (u64{w[2]} << 32) | w[3]};
}

bool op_MFVSCR(PpuState& s, const PpuInstruction& op)
{
	std::array<u32, 4> words = vr_words(s.vr[op.rd]);
	words[3] = s.vscr;
	s.vr[op.rd] = vr_from_words(words);
	return true;
}

bool op_MTVSCR(PpuState& s, const PpuInstruction& op)
{
	s.vscr = vr_words(s.vr[op.rb])[3] & 0x10001u;
	return true;
}

std::array<u8, 16> vr_bytes(const std::array<u64, 2>& v)
{
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 8; ++i)
	{
		out[i] = static_cast<u8>(v[0] >> (56 - i * 8));
		out[8 + i] = static_cast<u8>(v[1] >> (56 - i * 8));
	}
	return out;
}

std::array<u64, 2> vr_from_bytes(const std::array<u8, 16>& b)
{
	u64 hi = 0;
	u64 lo = 0;
	for (u32 i = 0; i < 8; ++i)
	{
		hi = (hi << 8) | b[i];
		lo = (lo << 8) | b[8 + i];
	}
	return {hi, lo};
}

bool op_VADDUBM(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 16; ++i)
	{
		out[i] = static_cast<u8>(a[i] + b[i]);
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VSUBUBM(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 16; ++i)
	{
		out[i] = static_cast<u8>(a[i] - b[i]);
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VSUBUBS(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 16; ++i)
	{
		out[i] = a[i] >= b[i] ? static_cast<u8>(a[i] - b[i]) : u8{0};
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VSUBSBS(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 16; ++i)
	{
		const s32 diff = static_cast<s8>(a[i]) - static_cast<s8>(b[i]);
		const s8 sat = diff > std::numeric_limits<s8>::max()
		                   ? std::numeric_limits<s8>::max()
		                   : (diff < std::numeric_limits<s8>::min()
		                          ? std::numeric_limits<s8>::min()
		                          : static_cast<s8>(diff));
		out[i] = static_cast<u8>(sat);
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VSUM4SHS(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out{};
	for (u32 i = 0; i < 4; ++i)
	{
		const s32 lo = static_cast<s16>(a[i] & 0xffffu);
		const s32 hi = static_cast<s16>(a[i] >> 16);
		const s64 sum = static_cast<s64>(lo) + hi + static_cast<s32>(b[i]);
		const s32 sat = sum > std::numeric_limits<s32>::max()
		                    ? std::numeric_limits<s32>::max()
		                    : (sum < std::numeric_limits<s32>::min()
		                           ? std::numeric_limits<s32>::min()
		                           : static_cast<s32>(sum));
		out[i] = static_cast<u32>(sat);
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VPKSHSS(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	const auto pack = [](u8 hi, u8 lo) -> u8
	{
		const s16 value = static_cast<s16>((static_cast<u16>(hi) << 8) | lo);
		if (value < -128)
			return 0x80;
		if (value > 127)
			return 0x7f;
		return static_cast<u8>(value);
	};
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 8; ++i)
	{
		out[i] = pack(b[2 * i], b[2 * i + 1]);
		out[8 + i] = pack(a[2 * i], a[2 * i + 1]);
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VMRGHB(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 8; ++i)
	{
		out[2 * i] = b[8 + i];
		out[2 * i + 1] = a[8 + i];
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VMULEUB(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u32, 4> out{};
	for (u32 i = 0; i < 4; ++i)
	{
		const u32 p0 = static_cast<u32>(a[4 * i]) * b[4 * i];
		const u32 p1 = static_cast<u32>(a[4 * i + 2]) * b[4 * i + 2];
		out[i] = (p0 << 16) | p1;
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VSLB(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	for (u32 i = 0; i < 16; ++i)
	{
		out[i] = static_cast<u8>(a[i] << (b[i] & 7u));
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VSLO(PpuState& s, const PpuInstruction& op)
{
	const std::array<u8, 16> a = vr_bytes(s.vr[op.ra]);
	const std::array<u8, 16> b = vr_bytes(s.vr[op.rb]);
	std::array<u8, 16> out{};
	const u32 shift = b[15] & 0x0fu;
	for (u32 i = 0; i < 16; ++i)
	{
		out[i] = i + shift < 16 ? a[i + shift] : u8{0};
	}
	s.vr[op.rd] = vr_from_bytes(out);
	return true;
}

bool op_VSLW(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = a[i] << (b[i] & 0x1f);
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VSPLTW(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> src = vr_words(s.vr[op.rb]);
	const u32 word = src[op.ra & 3];
	const std::array<u32, 4> out = {word, word, word, word};
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VADDFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = f32_bits(std::bit_cast<float>(a[i]) + std::bit_cast<float>(b[i]));
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VMADDFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	const std::array<u32, 4> c = vr_words(s.vr[op.frc]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = f32_bits(std::fma(std::bit_cast<float>(a[i]), std::bit_cast<float>(c[i]),
		                           std::bit_cast<float>(b[i])));
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VNMSUBFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	const std::array<u32, 4> c = vr_words(s.vr[op.frc]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = f32_bits(std::fma(-std::bit_cast<float>(a[i]), std::bit_cast<float>(c[i]),
		                            std::bit_cast<float>(b[i])));
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VRSQRTEFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = f32_bits(1.0f / std::sqrt(std::bit_cast<float>(b[i])));
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VSUBFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = f32_bits(std::bit_cast<float>(a[i]) - std::bit_cast<float>(b[i]));
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VREFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		out[i] = f32_bits(1.0f / std::bit_cast<float>(b[i]));
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VANDC(PpuState& s, const PpuInstruction& op)
{
	s.vr[op.rd][0] = s.vr[op.ra][0] & ~s.vr[op.rb][0];
	s.vr[op.rd][1] = s.vr[op.ra][1] & ~s.vr[op.rb][1];
	return true;
}

bool op_VPERM(PpuState& s, const PpuInstruction& op)
{
	u8 src[32] = {};
	u8 idx[32] = {};
	const std::array<u64, 2> a = s.vr[op.ra];
	const std::array<u64, 2> b = s.vr[op.rb];
	const std::array<u64, 2> c = s.vr[op.frc];
	for (int half = 0; half < 2; ++half)
	{
		for (int i = 0; i < 8; ++i)
		{
			src[half * 8 + i] = static_cast<u8>(a[half] >> (56 - i * 8));
			src[16 + half * 8 + i] = static_cast<u8>(b[half] >> (56 - i * 8));
			idx[half * 8 + i] = static_cast<u8>(c[half] >> (56 - i * 8));
		}
	}
	u8 out[32] = {};
	for (int i = 0; i < 32; ++i)
	{
		out[i] = src[idx[i] & 0x1f];
	}
	u64 hi = 0;
	u64 lo = 0;
	for (int i = 0; i < 8; ++i)
	{
		hi = (hi << 8) | out[i];
		lo = (lo << 8) | out[8 + i];
	}
	s.vr[op.rd][0] = hi;
	s.vr[op.rd][1] = lo;
	return true;
}

bool op_VSEL(PpuState& s, const PpuInstruction& op)
{
	const u64 c0 = s.vr[op.frc][0];
	const u64 c1 = s.vr[op.frc][1];
	s.vr[op.rd][0] = (s.vr[op.ra][0] & ~c0) | (s.vr[op.rb][0] & c0);
	s.vr[op.rd][1] = (s.vr[op.ra][1] & ~c1) | (s.vr[op.rb][1] & c1);
	return true;
}

bool op_VCMPEQFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		const float x = std::bit_cast<float>(a[i]);
		const float y = std::bit_cast<float>(b[i]);
		out[i] = (!std::isnan(x) && !std::isnan(y) && x == y) ? 0xffffffffu : 0u;
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VCMPGTFP(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	std::array<u32, 4> out = {};
	for (int i = 0; i < 4; ++i)
	{
		const float x = std::bit_cast<float>(a[i]);
		const float y = std::bit_cast<float>(b[i]);
		out[i] = (!std::isnan(x) && !std::isnan(y) && x > y) ? 0xffffffffu : 0u;
	}
	s.vr[op.rd] = vr_from_words(out);
	return true;
}

bool op_VMRGHW(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	s.vr[op.rd] = vr_from_words({a[0], b[0], a[1], b[1]});
	return true;
}

bool op_VMRGLW(PpuState& s, const PpuInstruction& op)
{
	const std::array<u32, 4> a = vr_words(s.vr[op.ra]);
	const std::array<u32, 4> b = vr_words(s.vr[op.rb]);
	s.vr[op.rd] = vr_from_words({a[2], b[2], a[3], b[3]});
	return true;
}

bool op_STVEWX(PpuState& s, const PpuInstruction& op)
{
	const u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]) & ~3u;
	const std::array<u32, 4> words = vr_words(s.vr[op.rs]);
	return st_be<u32>(s, addr, words[(addr & 0xf) >> 2]);
}

bool op_LVX(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]) & ~0xfu;
	u64 hi = 0;
	u64 lo = 0;
	if (!ld_be<u64>(s, ea, hi) || !ld_be<u64>(s, ea + 8, lo))
	{
		return false;
	}
	s.vr[op.rd][0] = hi;
	s.vr[op.rd][1] = lo;
	return true;
}

bool op_STVX(PpuState& s, const PpuInstruction& op)
{
	const u32 ea = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]) & ~0xfu;
	return st_be<u64>(s, ea, s.vr[op.rs][0]) && st_be<u64>(s, ea + 8, s.vr[op.rs][1]);
}

bool op_LVLX(PpuState& s, const PpuInstruction& op)
{
	const u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	const u32 ea = addr & ~0xfu;
	u64 hi = 0;
	u64 lo = 0;
	if (!ld_be<u64>(s, ea, hi) || !ld_be<u64>(s, ea + 8, lo))
	{
		return false;
	}
	u8 in[16] = {};
	for (u32 i = 0; i < 8; ++i)
	{
		in[i] = static_cast<u8>(hi >> (56 - i * 8));
		in[8 + i] = static_cast<u8>(lo >> (56 - i * 8));
	}
	const u32 shift = addr & 15;
	u8 out[16] = {};
	for (u32 i = 0; i + shift < 16; ++i)
	{
		out[i] = in[i + shift];
	}
	u64 ohi = 0;
	u64 olo = 0;
	for (u32 i = 0; i < 8; ++i)
	{
		ohi = (ohi << 8) | out[i];
		olo = (olo << 8) | out[8 + i];
	}
	s.vr[op.rd][0] = ohi;
	s.vr[op.rd][1] = olo;
	return true;
}

bool op_LVRX(PpuState& s, const PpuInstruction& op)
{
	const u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	const u32 ea = addr & ~0xfu;
	u64 hi = 0;
	u64 lo = 0;
	if (!ld_be<u64>(s, ea, hi) || !ld_be<u64>(s, ea + 8, lo))
	{
		return false;
	}
	u8 in[16] = {};
	for (u32 i = 0; i < 8; ++i)
	{
		in[i] = static_cast<u8>(hi >> (56 - i * 8));
		in[8 + i] = static_cast<u8>(lo >> (56 - i * 8));
	}
	const u32 tail = addr & 15;
	u8 out[16] = {};
	for (u32 i = 0; i < tail; ++i)
	{
		out[16 - tail + i] = in[i];
	}
	u64 ohi = 0;
	u64 olo = 0;
	for (u32 i = 0; i < 8; ++i)
	{
		ohi = (ohi << 8) | out[i];
		olo = (olo << 8) | out[8 + i];
	}
	s.vr[op.rd][0] = ohi;
	s.vr[op.rd][1] = olo;
	return true;
}

bool op_STVLX(PpuState& s, const PpuInstruction& op)
{
	const u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	const u32 tail = addr & 15;
	u8 bytes[16] = {};
	for (u32 i = 0; i < 8; ++i)
	{
		bytes[i] = static_cast<u8>(s.vr[op.rs][0] >> (56 - i * 8));
		bytes[8 + i] = static_cast<u8>(s.vr[op.rs][1] >> (56 - i * 8));
	}
	for (u32 i = 0; i < 16 - tail; ++i)
	{
		if (!st_be<u8>(s, addr + i, bytes[i]))
		{
			return false;
		}
	}
	return true;
}

bool op_STVRX(PpuState& s, const PpuInstruction& op)
{
	const u32 addr = static_cast<u32>((op.ra ? s.gpr[op.ra] : 0) + s.gpr[op.rb]);
	const u32 tail = addr & 15;
	u8 bytes[16] = {};
	for (u32 i = 0; i < 8; ++i)
	{
		bytes[i] = static_cast<u8>(s.vr[op.rs][0] >> (56 - i * 8));
		bytes[8 + i] = static_cast<u8>(s.vr[op.rs][1] >> (56 - i * 8));
	}
	for (u32 i = 15; i > 15 - tail; --i)
	{
		if (!st_be<u8>(s, addr - 16 + i, bytes[i]))
		{
			return false;
		}
	}
	return true;
}

bool invalid(PpuState& s, const PpuInstruction&)
{
	s.illegal = true;
	s.illegal_pc = static_cast<u32>(s.nia);
	s.halted = true;
	return false;
}

// ---------------------------------------------------------------------------
// Dispatcher
// ---------------------------------------------------------------------------

using handler_t = bool (*)(PpuState&, const PpuInstruction&);

// clang-format off
#define CASE(X) case PpuOpcode::X: return op_##X(s, op)
#define CASE2(X, FN) case PpuOpcode::X: return FN(s, op)

bool dispatch(PpuState& s, const PpuInstruction& op)
{
	switch (op.op)
	{
		CASE(ADD); CASE(ADDIS); CASE(ADDI); CASE(ADDIC); CASE(ADDC);
		CASE(ADDE); CASE(ADDME); CASE(ADDZE);
		CASE(SUBF); CASE(SUBFC); CASE(SUBFE); CASE(SUBFME); CASE(SUBFZE); CASE(SUBFIC);
		CASE(NEG); CASE(MULLI); CASE(MULLW); CASE(MULLD);
		CASE(DIVW); CASE(DIVWU); CASE(DIVD); CASE(DIVDU);
		CASE(MULHW); CASE(MULHWU); CASE(MULHD); CASE(MULHDU);
		CASE(AND); CASE(ANDC); CASE(ANDI); CASE(ANDIS);
		CASE(NAND); CASE(OR); CASE(ORC); CASE(ORI); CASE(ORIS);
		CASE(NOR); CASE(XOR); CASE(XORI); CASE(XORIS); CASE(EQV);
		CASE(CMP); CASE(CMPL); CASE(CMPI); CASE(CMPLI);
		CASE(CNTLZW); CASE(CNTLZD);
		CASE(EXTSB); CASE(EXTSH); CASE(EXTSW);
		CASE(SLW); CASE(SRW); CASE(SRAW); CASE(SLD); CASE(SRD); CASE(SRAD);
		CASE(SRAWI); CASE(SRADI);
		CASE(RLWIMI); CASE(RLWINM); CASE(RLWNM);
		CASE(RLDICL); CASE(RLDICR); CASE(RLDIC); CASE(RLDIMI); CASE(RLDCL); CASE(RLDCR);
		CASE(B); CASE(BC); CASE(BCLR); CASE(BCCTR);
		CASE(MCRF);
		CASE(CRAND); CASE(CRANDC); CASE(CRNAND); CASE(CRNOR); CASE(CROR); CASE(CRORC); CASE(CRXOR); CASE(CREQV);
		CASE(TW); CASE(TD); CASE2(TWI, op_TW); CASE2(TDI, op_TD);
		CASE2(SC, op_SC);
		CASE(MFSPR); CASE(MTSPR); CASE(MFTB);
		CASE2(MFCR, op_MFCR); CASE2(MFOCRF, op_MFOCRF); CASE2(MTOCRF, op_MTOCRF); CASE2(MTCRF, op_MTOCRF);
		CASE(LWZ); CASE(LWZU); CASE(LBZ); CASE(LBZU);
		CASE(STW); CASE(STWU); CASE(STB); CASE(STBU);
		CASE(LHZ); CASE(LHZU); CASE(LHA); CASE(LHAU);
		CASE(STH); CASE(STHU);
		CASE(LMW); CASE(STMW);
		CASE(LD); CASE(LDU); CASE(LWA); CASE(STD); CASE(STDU);
		CASE(LWZX); CASE(LWZUX); CASE(LBZX); CASE(LBZUX);
		CASE(STWX); CASE(STWUX); CASE(STBX); CASE(STBUX);
		CASE(LHZX); CASE(LHZUX); CASE(LHAX); CASE(LHAUX);
		CASE(STHX); CASE(STHUX);
		CASE(LDX); CASE(LDUX); CASE(LWAX); CASE(LWAUX);
		CASE(STDX); CASE(STDUX);
		CASE2(LWARX, op_LWARX); CASE2(LDARX, op_LDARX);
		CASE2(STWCX, op_STWCX); CASE2(STDCX, op_STDCX);
		CASE2(LWBRX, op_LWBRX); CASE2(LHBRX, op_LHBRX); CASE2(LDBRX, op_LDBRX);
		CASE2(STWBRX, op_STWBRX); CASE2(STHBRX, op_STHBRX); CASE2(STDBRX, op_STDBRX);
		CASE2(LSWX, op_LSWX); CASE2(STSWX, op_STSWX); CASE2(LSWI, op_LSWI); CASE2(STSWI, op_STSWI);
		CASE2(LFS, op_LFS); CASE2(LFSU, op_LFSU); CASE2(LFD, op_LFD); CASE2(LFDU, op_LFDU);
		CASE2(STFS, op_STFS); CASE2(STFSU, op_STFSU); CASE2(STFD, op_STFD); CASE2(STFDU, op_STFDU);
		CASE2(LFSX, op_LFSX); CASE2(LFSUX, op_LFSUX); CASE2(LFDX, op_LFDX); CASE2(LFDUX, op_LFDUX);
		CASE2(STFSX, op_STFSX); CASE2(STFSUX, op_STFSUX); CASE2(STFDX, op_STFDX); CASE2(STFDUX, op_STFDUX);
		CASE2(STFIWX, op_STFIWX);
		CASE2(DCBZ, op_DCBZ); CASE2(DCBI, op_DC); CASE2(DCBF, op_DC); CASE2(DCBST, op_DC);
		CASE2(DCBT, op_DC); CASE2(DCBTST, op_DC); CASE2(ICBI, op_DC);
		CASE(VXOR); CASE(VOR); CASE(VADDUBM); CASE(VSUBUBM); CASE(VSUBUBS); CASE(VSUBSBS); CASE(VSUM4SHS);
		CASE(VSPLTISW); CASE(VCFSX); CASE(VSLDOI);
		CASE(VSLB); CASE(VSLO); CASE(VSLW); CASE(VSPLTW); CASE(VADDFP); CASE(VMADDFP); CASE(VNMSUBFP);
		CASE(VRSQRTEFP); CASE(VREFP); CASE(VSUBFP); CASE(VPERM); CASE(VANDC);
		CASE(VSEL); CASE(VCMPEQFP);
		CASE(VCMPGTFP); CASE(VPKSHSS); CASE(VMRGHB); CASE(VMULEUB); CASE(VMRGHW); CASE(VMRGLW);
		CASE(LVX); CASE(STVX); CASE(LVLX); CASE(LVRX); CASE(STVLX); CASE(STVRX);
		CASE(STVEWX);
		CASE2(EIEIO, op_SYNC); CASE2(SYNC, op_SYNC); CASE2(SYNC_L, op_SYNC); CASE2(ISYNC, op_SYNC);
		CASE(MFVSCR); CASE(MTVSCR);
		CASE(FADD); CASE(FADDS); CASE(FSUB); CASE(FSUBS);
		CASE(FMUL); CASE(FMULS); CASE(FDIV); CASE(FDIVS); CASE(FSQRT); CASE(FSQRTS);
		CASE(FMADD); CASE(FMADDS); CASE(FMSUB); CASE(FMSUBS);
		CASE(FNMADD); CASE(FNMADDS); CASE(FNMSUB); CASE(FNMSUBS);
		CASE(FSEL); CASE(FRES); CASE(FRSQRTE); CASE(FRSP);
		CASE(FMR); CASE(FNEG); CASE(FABS); CASE(FNABS);
		CASE(FCMPU); CASE2(FCMPO, op_FCMPU);
		CASE(FCTIW); CASE(FCTIWZ); CASE(FCTID); CASE(FCTIDZ); CASE(FCFID);
		CASE(MFFS); CASE(MTFSF); CASE(MTFSB0); CASE(MTFSB1); CASE(MTFSFI); CASE(MCRFS);
		CASE2(NOP, op_NOOP);
		// clang-format on
	default:
		return invalid(s, op);
	}
}
#undef CASE
#undef CASE2

} // namespace
} // namespace cellforge::ppu
namespace cellforge::ppu {

bool ppu_step(PpuState& state, debug::TraceRecorder* trace, u32 trace_id)
{
	if (state.halted)
	{
		return false;
	}

	state.fetch_fault = false;
	state.memory_fault = false;
	state.illegal_word = 0;

	// A branch to a module export must land on the handler rather than on the
	// four bytes the stub occupies, so the far jump is resolved before the fetch.
	// RPCS3 gets this by registering a decoder entry at the stub address
	// (`ppu_register_function_at`, PPUThread.cpp:1154) and firing
	// `ppu_far_jump` from it; consulting the table here is the same interception
	// without the function-registration machinery.
	//
	// Note the stub address is usually *not* backed by RAM -- the loader may
	// never write it -- so this also has to come before the `mem.valid` fetch
	// check below, or a perfectly valid export call would fault as a bad fetch.
	if (state.far_jumps != nullptr)
	{
		const ExportCallResult dispatched = state.far_jumps->call(state, state.now_ms);
		if (dispatched == ExportCallResult::dispatched ||
		    dispatched == ExportCallResult::blocked)
		{
			// `call` already positioned `nia` past the stub. Returning true
			// reports a consumed step, and skipping the fall-through advance is
			// what keeps the two from double-counting. A blocked call leaves
			// `state.blocked` set so the run loop can park the thread.
			return true;
		}
		if (dispatched == ExportCallResult::unresolved_export)
		{
			state.illegal = true;
			state.illegal_pc = static_cast<u32>(state.nia);
			state.halted = true;
			return false;
		}
		// not_a_far_jump: ordinary guest code, fall through to the fetch.
	}

	if (state.nia & 3)
	{
		state.illegal = true;
		state.fetch_fault = true;
		state.memory_fault = true;
		state.illegal_pc = static_cast<u32>(state.nia);
		state.halted = true;
		return false;
	}
	const u32 ea = static_cast<u32>(state.nia);
	if (!state.mem.valid(ea, 4))
	{
		state.illegal = true;
		state.fetch_fault = true;
		state.memory_fault = true;
		state.illegal_pc = ea;
		state.halted = true;
		return false;
	}
	const u8* p = state.mem.cptr(ea);
	const u32 word = (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
	state.illegal_word = word;
	const PpuInstruction inst = ppu_decode(word);
	if (trace != nullptr)
	{
		trace->record(debug::Stream::Ppu, ea, word, trace_id, 0);
	}

	// A step is consumed even when the handler faults the thread (SC, traps):
	// the caller is responsible for counting. Only fetch-side faults and an
	// already-halted thread return false (i.e. no instruction was fetched).
	if (!dispatch(state, inst))
	{
		return true;
	}
	state.nia += 4;
	return true;
}

PpuRunResult ppu_run(PpuState& state, u64 max_steps, debug::TraceRecorder* trace,
                     u32 trace_id)
{
	PpuRunResult result;
	while (true)
	{
		if (state.blocked)
		{
			result.blocked = true;
			break;
		}
		if (state.halted)
		{
			result.halted = true;
			break;
		}
		if (result.steps >= max_steps)
		{
			result.step_limit = true;
			break;
		}
		if (!ppu_step(state, trace, trace_id))
		{
			continue;
		}
		result.steps++;
	}
	result.illegal = state.illegal;
	result.fetch_fault = state.fetch_fault;
	result.memory_fault = state.memory_fault;
	result.illegal_pc = static_cast<u32>(state.illegal_pc);
	result.illegal_word = state.illegal_word;
	return result;
}

} // namespace cellforge::ppu
