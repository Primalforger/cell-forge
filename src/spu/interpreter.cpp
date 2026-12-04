#include "interpreter.h"
#include "mfc.h"

#include <bit>
#include <cmath>
#include <limits>
#include <cstdlib>

// CellForge SPU reference interpreter.
//
// Semantics are transliterated from the active (SSE-based) interpreter in
// RPCS3 (SPUInterpreter.cpp) into scalar big-endian lane arithmetic, using the
// exact FPSCR/status behavior of that code. Known simplifications versus a full
// PS3 SPU (marked along the way and in the roadmap):
//   - FPSCR is a status-bit model only, no latch/enable bits;
//   - double-precision ops in the active interpreter do not raise FPSCR flags;
//   - the CBX..CDX "Unexpected SP value" trap is not emulated.
//
// Channel and MFC behaviour lives in mfc.cpp; DMA executes synchronously.

namespace cellforge::spu {
namespace {

using detail::kSpuRawOpcodes;

// ---------------------------------------------------------------------------
// Constant tables (byte-for-byte from RPCS3 SPUThread.cpp)
// ---------------------------------------------------------------------------

constexpr u32 spu_frest_fraction_lut[32] = {
	0x7FFBE0, 0x7F87A6, 0x70EF72, 0x708B40, 0x638B12, 0x633AEA, 0x5792C4, 0x574AA0,
	0x4CCA7E, 0x4C9262, 0x430A44, 0x42D62A, 0x3A2E12, 0x39FDFA, 0x3215E4, 0x31F1D2,
	0x2AA9BE, 0x2A85AC, 0x23D59A, 0x23BD8E, 0x1D8576, 0x1D8576, 0x17AD5A, 0x17AD5A,
	0x124543, 0x124543, 0x0D392D, 0x0D392D, 0x08851A, 0x08851A, 0x041D07, 0x041D07};

constexpr u32 spu_frsqest_fraction_lut[64] = {
	0x350160, 0x34E954, 0x2F993D, 0x2F993D, 0x2AA523, 0x2AA523, 0x26190D, 0x26190D,
	0x21E4F9, 0x21E4F9, 0x1E00E9, 0x1E00E9, 0x1A5CD9, 0x1A5CD9, 0x16F8CB, 0x16F8CB,
	0x13CCC0, 0x13CCC0, 0x10CCB3, 0x10CCB3, 0x0E00AA, 0x0E00AA, 0x0B58A1, 0x0B58A1,
	0x08D498, 0x08D498, 0x067491, 0x067491, 0x043089, 0x043089, 0x020C83, 0x020C83,
	0x7FFDF4, 0x7FD1DE, 0x7859C8, 0x783DBA, 0x71559C, 0x71559C, 0x6AE57C, 0x6AE57C,
	0x64F561, 0x64F561, 0x5F7149, 0x5F7149, 0x5A4D33, 0x5A4D33, 0x55811F, 0x55811F,
	0x51050F, 0x51050F, 0x4CC8FE, 0x4CC8FE, 0x48D0F0, 0x48D0F0, 0x4510E4, 0x4510E4,
	0x4180D7, 0x4180D7, 0x3E24CC, 0x3E24CC, 0x3AF4C3, 0x3AF4C3, 0x37E8BA, 0x37E8BA};

constexpr u32 spu_frest_exponent_lut[256] = {
	0x7F800000, 0x7E000000, 0x7D800000, 0x7D000000, 0x7C800000, 0x7C000000, 0x7B800000, 0x7B000000, 0x7A800000, 0x7A000000, 0x79800000, 0x79000000, 0x78800000, 0x78000000, 0x77800000, 0x77000000,
	0x76800000, 0x76000000, 0x75800000, 0x75000000, 0x74800000, 0x74000000, 0x73800000, 0x73000000, 0x72800000, 0x72000000, 0x71800000, 0x71000000, 0x70800000, 0x70000000, 0x6F800000, 0x6F000000,
	0x6E800000, 0x6E000000, 0x6D800000, 0x6D000000, 0x6C800000, 0x6C000000, 0x6B800000, 0x6B000000, 0x6A800000, 0x6A000000, 0x69800000, 0x69000000, 0x68800000, 0x68000000, 0x67800000, 0x67000000,
	0x66800000, 0x66000000, 0x65800000, 0x65000000, 0x64800000, 0x64000000, 0x63800000, 0x63000000, 0x62800000, 0x62000000, 0x61800000, 0x61000000, 0x60800000, 0x60000000, 0x5F800000, 0x5F000000,
	0x5E800000, 0x5E000000, 0x5D800000, 0x5D000000, 0x5C800000, 0x5C000000, 0x5B800000, 0x5B000000, 0x5A800000, 0x5A000000, 0x59800000, 0x59000000, 0x58800000, 0x58000000, 0x57800000, 0x57000000,
	0x56800000, 0x56000000, 0x55800000, 0x55000000, 0x54800000, 0x54000000, 0x53800000, 0x53000000, 0x52800000, 0x52000000, 0x51800000, 0x51000000, 0x50800000, 0x50000000, 0x4F800000, 0x4F000000,
	0x4E800000, 0x4E000000, 0x4D800000, 0x4D000000, 0x4C800000, 0x4C000000, 0x4B800000, 0x4B000000, 0x4A800000, 0x4A000000, 0x49800000, 0x49000000, 0x48800000, 0x48000000, 0x47800000, 0x47000000,
	0x46800000, 0x46000000, 0x45800000, 0x45000000, 0x44800000, 0x44000000, 0x43800000, 0x43000000, 0x42800000, 0x42000000, 0x41800000, 0x41000000, 0x40800000, 0x40000000, 0x3F800000, 0x3F000000,
	0x3E800000, 0x3E000000, 0x3D800000, 0x3D000000, 0x3C800000, 0x3C000000, 0x3B800000, 0x3B000000, 0x3A800000, 0x3A000000, 0x39800000, 0x39000000, 0x38800000, 0x38000000, 0x37800000, 0x37000000,
	0x36800000, 0x36000000, 0x35800000, 0x35000000, 0x34800000, 0x34000000, 0x33800000, 0x33000000, 0x32800000, 0x32000000, 0x31800000, 0x31000000, 0x30800000, 0x30000000, 0x2F800000, 0x2F000000,
	0x2E800000, 0x2E000000, 0x2D800000, 0x2D000000, 0x2C800000, 0x2C000000, 0x2B800000, 0x2B000000, 0x2A800000, 0x2A000000, 0x29800000, 0x29000000, 0x28800000, 0x28000000, 0x27800000, 0x27000000,
	0x26800000, 0x26000000, 0x25800000, 0x25000000, 0x24800000, 0x24000000, 0x23800000, 0x23000000, 0x22800000, 0x22000000, 0x21800000, 0x21000000, 0x20800000, 0x20000000, 0x1F800000, 0x1F000000,
	0x1E800000, 0x1E000000, 0x1D800000, 0x1D000000, 0x1C800000, 0x1C000000, 0x1B800000, 0x1B000000, 0x1A800000, 0x1A000000, 0x19800000, 0x19000000, 0x18800000, 0x18000000, 0x17800000, 0x17000000,
	0x16800000, 0x16000000, 0x15800000, 0x15000000, 0x14800000, 0x14000000, 0x13800000, 0x13000000, 0x12800000, 0x12000000, 0x11800000, 0x11000000, 0x10800000, 0x10000000, 0x0F800000, 0x0F000000,
	0x0E800000, 0x0E000000, 0x0D800000, 0x0D000000, 0x0C800000, 0x0C000000, 0x0B800000, 0x0B000000, 0x0A800000, 0x0A000000, 0x09800000, 0x09000000, 0x08800000, 0x08000000, 0x07800000, 0x07000000,
	0x06800000, 0x06000000, 0x05800000, 0x05000000, 0x04800000, 0x04000000, 0x03800000, 0x03000000, 0x02800000, 0x02000000, 0x01800000, 0x01000000, 0x00800000, 0x00000000, 0x00000000, 0x00000000};

constexpr u32 spu_frsqest_exponent_lut[256] = {
	0x7F800000, 0x5E800000, 0x5E800000, 0x5E000000, 0x5E000000, 0x5D800000, 0x5D800000, 0x5D000000, 0x5D000000, 0x5C800000, 0x5C800000, 0x5C000000, 0x5C000000, 0x5B800000, 0x5B800000, 0x5B000000,
	0x5B000000, 0x5A800000, 0x5A800000, 0x5A000000, 0x5A000000, 0x59800000, 0x59800000, 0x59000000, 0x59000000, 0x58800000, 0x58800000, 0x58000000, 0x58000000, 0x57800000, 0x57800000, 0x57000000,
	0x57000000, 0x56800000, 0x56800000, 0x56000000, 0x56000000, 0x55800000, 0x55800000, 0x55000000, 0x55000000, 0x54800000, 0x54800000, 0x54000000, 0x54000000, 0x53800000, 0x53800000, 0x53000000,
	0x53000000, 0x52800000, 0x52800000, 0x52000000, 0x52000000, 0x51800000, 0x51800000, 0x51000000, 0x51000000, 0x50800000, 0x50800000, 0x50000000, 0x50000000, 0x4F800000, 0x4F800000, 0x4F000000,
	0x4F000000, 0x4E800000, 0x4E800000, 0x4E000000, 0x4E000000, 0x4D800000, 0x4D800000, 0x4D000000, 0x4D000000, 0x4C800000, 0x4C800000, 0x4C000000, 0x4C000000, 0x4B800000, 0x4B800000, 0x4B000000,
	0x4B000000, 0x4A800000, 0x4A800000, 0x4A000000, 0x4A000000, 0x49800000, 0x49800000, 0x49000000, 0x49000000, 0x48800000, 0x48800000, 0x48000000, 0x48000000, 0x47800000, 0x47800000, 0x47000000,
	0x47000000, 0x46800000, 0x46800000, 0x46000000, 0x46000000, 0x45800000, 0x45800000, 0x45000000, 0x45000000, 0x44800000, 0x44800000, 0x44000000, 0x44000000, 0x43800000, 0x43800000, 0x43000000,
	0x43000000, 0x42800000, 0x42800000, 0x42000000, 0x42000000, 0x41800000, 0x41800000, 0x41000000, 0x41000000, 0x40800000, 0x40800000, 0x40000000, 0x40000000, 0x3F800000, 0x3F800000, 0x3F000000,
	0x3F000000, 0x3E800000, 0x3E800000, 0x3E000000, 0x3E000000, 0x3D800000, 0x3D800000, 0x3D000000, 0x3D000000, 0x3C800000, 0x3C800000, 0x3C000000, 0x3C000000, 0x3B800000, 0x3B800000, 0x3B000000,
	0x3B000000, 0x3A800000, 0x3A800000, 0x3A000000, 0x3A000000, 0x39800000, 0x39800000, 0x39000000, 0x39000000, 0x38800000, 0x38800000, 0x38000000, 0x38000000, 0x37800000, 0x37800000, 0x37000000,
	0x37000000, 0x36800000, 0x36800000, 0x36000000, 0x36000000, 0x35800000, 0x35800000, 0x35000000, 0x35000000, 0x34800000, 0x34800000, 0x34000000, 0x34000000, 0x33800000, 0x33800000, 0x33000000,
	0x33000000, 0x32800000, 0x32800000, 0x32000000, 0x32000000, 0x31800000, 0x31800000, 0x31000000, 0x31000000, 0x30800000, 0x30800000, 0x30000000, 0x30000000, 0x2F800000, 0x2F800000, 0x2F000000,
	0x2F000000, 0x2E800000, 0x2E800000, 0x2E000000, 0x2E000000, 0x2D800000, 0x2D800000, 0x2D000000, 0x2D000000, 0x2C800000, 0x2C800000, 0x2C000000, 0x2C000000, 0x2B800000, 0x2B800000, 0x2B000000,
	0x2B000000, 0x2A800000, 0x2A800000, 0x2A000000, 0x2A000000, 0x29800000, 0x29800000, 0x29000000, 0x29000000, 0x28800000, 0x28800000, 0x28000000, 0x28000000, 0x27800000, 0x27800000, 0x27000000,
	0x27000000, 0x26800000, 0x26800000, 0x26000000, 0x26000000, 0x25800000, 0x25800000, 0x25000000, 0x25000000, 0x24800000, 0x24800000, 0x24000000, 0x24000000, 0x23800000, 0x23800000, 0x23000000,
	0x23000000, 0x22800000, 0x22800000, 0x22000000, 0x22000000, 0x21800000, 0x21800000, 0x21000000, 0x21000000, 0x20800000, 0x20800000, 0x20000000, 0x20000000, 0x1F800000, 0x1F800000, 0x1F000000};

// g_spu_imm.scale for CSFLT/CFLTS/etc: scale[i] = 2^(i-155).
float spu_scale_value(u32 i)
{
	static const std::array<float, 256> table = [] {
		std::array<float, 256> t{};
		for (u32 k = 0; k < 256; k++)
		{
			t[k] = std::ldexp(1.0f, static_cast<int>(k) - 155);
		}
		return t;
	}();
	return (i < 256) ? table[i] : 0.0f;
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

inline VReg& reg(SpuState& s, u32 i)
{
	return s.r[i];
}

inline const VReg& reg(const SpuState& s, u32 i)
{
	return s.r[i];
}

inline u32 word3(const SpuState& s, u32 i)
{
	return reg(s, i).u32(3);
}

inline u32 hexp(u32 bits) // biased exponent of an IEEE float bit pattern
{
	return (bits >> 23) & 0xff;
}

inline bool is_extended(u32 bits) // exponent all ones (Inf/NaN extended range)
{
	return hexp(bits) == 255;
}

inline bool is_denormal(u32 bits)
{
	return hexp(bits) == 0;
}

inline float f32_bits(u32 bits)
{
	return std::bit_cast<float>(bits);
}

inline u32 bits_of(float f)
{
	return std::bit_cast<u32>(f);
}

// Truncating float->s32 conversion matching _mm_cvttps_epi32 (clamped, NaN -> INT_MIN).
inline u32 cvtt_s32(float v)
{
	if (std::isnan(v) || v < -2147483648.0f)
	{
		return 0x80000000u;
	}
	if (v >= 2147483648.0f)
	{
		return 0x7FFFFFFFu;
	}
	return static_cast<s32>(v);
}

// ---------------------------------------------------------------------------
// Handlers. Each returns true to advance PC by 4; false means control flow was
// changed (branch target written into state.pc) or execution must stop.
// ---------------------------------------------------------------------------

bool op_system_stop(SpuState& s, const SpuInstruction& op)
{
	const u32 code = op.raw & 0x3fffu;
	s.halted = true;
	s.halted_by_halt = false;
	s.halted_by_stop = true;
	s.signal_code = code;
	s.status = (s.status & 0xffffu) | (code << 16);
	s.status |= kSpuStatusStoppedByStop;
	s.status &= ~kSpuStatusRunning;
	s.pc += 4;
	s.npc = s.pc | (s.interrupt_enabled ? 1u : 0u);
	s.set_class_int_stat(1, int2::kStopAndSignal);
	return false;
}

bool op_system_stopd(SpuState& s, const SpuInstruction&)
{
	constexpr u32 code = 0x3fffu;
	s.halted = true;
	s.halted_by_halt = false;
	s.halted_by_stop = true;
	s.signal_code = code;
	s.status = (s.status & 0xffffu) | (code << 16);
	s.status |= kSpuStatusStoppedByStop;
	s.status &= ~kSpuStatusRunning;
	s.pc += 4;
	s.npc = s.pc | (s.interrupt_enabled ? 1u : 0u);
	s.set_class_int_stat(1, int2::kStopAndSignal);
	return false;
}

bool op_syscall(SpuState& s, const SpuInstruction&)
{
	s.r[0].set_u32(3, s.pc + 4);
	s.pc = 0xa70u;
	s.npc = s.pc | (s.interrupt_enabled ? 1u : 0u);
	return false;
}

bool deliver_interrupt_internal(SpuState& s, u32 next_pc)
{
	if (!s.interrupt_enabled || !s.event_count)
	{
		return false;
	}

	s.interrupt_enabled = false;
	s.srr0 = next_pc;
	const u32 vector = s.ls.read_word(0);
	s.trace_spu("interrupt-vector", vector, next_pc, 1u);
	s.pc = ((vector & 0xfd80007f) == 0x30000000) ? ((vector >> 5) & 0x3fffc) : 0u;
	return true;
}

void set_interrupt_status(SpuState& s, const SpuInstruction& op)
{
	// 'e' = enable interrupts, 'd' = disable interrupts (e&d is UB on hardware).
	if (op.d)
	{
		s.interrupt_enabled = false;
	}
	if (op.e && !op.d)
	{
		if (s.event_mask & spevent::INTR_BUSY_CHECK)
		{
			s.illegal = true;
			s.illegal_pc = s.pc;
			s.halted = true;
			s.halted_by_halt = true;
			return;
		}
		s.interrupt_enabled = true;
	}
	deliver_interrupt_internal(s, s.pc);
}

template <typename T>
T addw(T a, T b)
{
	return static_cast<T>(static_cast<u32>(a) + static_cast<u32>(b));
}

bool op_arith_a(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) + reg(s, op.rb).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_ah(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) + reg(s, op.rb).u16(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_ai(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) + static_cast<u32>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_ahi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) + static_cast<u16>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_sf(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.rb).u32(i) - reg(s, op.ra).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_sfh(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.rb).u16(i) - reg(s, op.ra).u16(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_sfi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, static_cast<u32>(op.si10) - reg(s, op.ra).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_arith_sfhi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(op.si10) - reg(s, op.ra).u16(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_and(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) & reg(s, op.rb).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_or(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) | reg(s, op.rb).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_xor(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) ^ reg(s, op.rb).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_nand(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, ~(reg(s, op.ra).u32(i) & reg(s, op.rb).u32(i)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_nor(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, ~(reg(s, op.ra).u32(i) | reg(s, op.rb).u32(i)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_eqv(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, ~(reg(s, op.ra).u32(i) ^ reg(s, op.rb).u32(i)));
	}
	reg(s, op.rt) = out;
	return true;
}

// ANDC: rt = ra & ~rb   (RPCS3: gv_andn(rb, ra))
bool op_logic_andc(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) & ~reg(s, op.rb).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

// ORC: rt = ra | ~rb
bool op_logic_orc(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) | ~reg(s, op.rb).u32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_andi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) & static_cast<u32>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_andhi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) & static_cast<u16>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_andbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) & static_cast<u8>(op.i8u));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_ori(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) | static_cast<u32>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_orhi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) | static_cast<u16>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_orbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) | static_cast<u8>(op.i8u));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_xori(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) ^ static_cast<u32>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_xorhi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) ^ static_cast<u16>(op.si10));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_xorbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) ^ static_cast<u8>(op.i8u));
	}
	reg(s, op.rt) = out;
	return true;
}

// CG: generate carry: rt = (ra + rb) >> 32 per word. RPCS3: xor trick.
bool op_arith_cg(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		const u32 b = reg(s, op.rb).u32(i);
		const u32 ap = a ^ 0x7FFFFFFFu;
		const u32 bp = b ^ 0x80000000u;
		const bool gt = static_cast<s32>(bp) > static_cast<s32>(ap);
		out.set_u32(i, gt ? 1u : 0u);
	}
	reg(s, op.rt) = out;
	return true;
}

// CG: RPCS3 XOR trick: carry = (bp > ap) where ap = a^0x7fffffff, bp = b^0x80000000.
bool op_arith_cgx(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u64 carry = reg(s, op.rt).u32(i) & 1;
		const u64 sum = carry + reg(s, op.ra).u32(i) + reg(s, op.rb).u32(i);
		out.set_u32(i, static_cast<u32>(sum >> 32));
	}
	reg(s, op.rt) = out;
	return true;
}

// BG: borrow generate (RPCS3 parity): rt = (ra <= rb) ? 1 : 0.
bool op_arith_bg(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, (reg(s, op.ra).u32(i) <= reg(s, op.rb).u32(i)) ? 1u : 0u);
	}
	reg(s, op.rt) = out;
	return true;
}

// BGX: borrow generate extended: rt = (rb - ra - (1 - carry)) >= 0.
bool op_arith_bgx(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s64 result = u64{reg(s, op.rb).u32(i)} - u64{reg(s, op.ra).u32(i)} - (1 - (reg(s, op.rt).u32(i) & 1));
		out.set_u32(i, result >= 0 ? 1u : 0u);
	}
	reg(s, op.rt) = out;
	return true;
}

// ADDX: rt = ra + rb + (rt & 1)
bool op_arith_addx(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) + reg(s, op.rb).u32(i) + (reg(s, op.rt).u32(i) & 1));
	}
	reg(s, op.rt) = out;
	return true;
}

// SFX: rt = rb - ra - (1 - (rt & 1))
bool op_arith_sfx(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.rb).u32(i) - reg(s, op.ra).u32(i) - (1 - (reg(s, op.rt).u32(i) & 1)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rot(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, std::rotl(reg(s, op.ra).u32(i), reg(s, op.rb).u32(i) & 0x1f));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rotm(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, static_cast<u32>((u64{reg(s, op.ra).u32(i)} >> ((0 - reg(s, op.rb).u32(i)) & 0x3f))));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rotma(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_s32(i, static_cast<s32>(static_cast<s64>(reg(s, op.ra).s32(i)) >> ((0 - reg(s, op.rb).u32(i)) & 0x3f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_shl(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, static_cast<u32>(u64{reg(s, op.ra).u32(i)} << (reg(s, op.rb).u32(i) & 0x3f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_roth(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(std::rotl<u16>(reg(s, op.ra).u16(i), reg(s, op.rb).u16(i) & 0xf)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rothm(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(u32{reg(s, op.ra).u16(i)} >> ((0 - reg(s, op.rb).u16(i)) & 0x1f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rotmah(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_s16(i, static_cast<s16>(static_cast<s32>(reg(s, op.ra).s16(i)) >> ((0 - reg(s, op.rb).u16(i)) & 0x1f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_shlh(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(u32{reg(s, op.ra).u16(i)} << (reg(s, op.rb).u16(i) & 0x1f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_roti(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, std::rotl(reg(s, op.ra).u32(i), op.i7u & 0x1f));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rotmi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, static_cast<u32>(u64{reg(s, op.ra).u32(i)} >> ((0 - op.i7u) & 0x3f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rotmai(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_s32(i, static_cast<s32>(static_cast<s64>(reg(s, op.ra).s32(i)) >> ((0 - op.i7u) & 0x3f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_shli(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, static_cast<u32>(u64{reg(s, op.ra).u32(i)} << (op.i7u & 0x3f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rothi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(std::rotl<u16>(reg(s, op.ra).u16(i), op.i7u & 0xf)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rothmi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(u32{reg(s, op.ra).u16(i)} >> ((0 - op.i7u) & 0x1f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_rotmahi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_s16(i, static_cast<s16>(static_cast<s32>(reg(s, op.ra).s16(i)) >> ((0 - op.i7u) & 0x1f)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shift_shlhi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(u32{reg(s, op.ra).u16(i)} << (op.i7u & 0x1f)));
	}
	reg(s, op.rt) = out;
	return true;
}

// Quadword (128-bit) shift/rotate instructions.
bool op_shiftq_rotqby(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = word3(s, op.rb) & 0xf;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, a.byte((i + n) & 0xf));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqbybi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (word3(s, op.rb) >> 3) & 0xf;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, a.byte((i + n) & 0xf));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqbyi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = op.i7u & 0xf;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, a.byte((i + n) & 0xf));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqmby(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (0 - word3(s, op.rb)) & 0x1f;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, i >= n ? a.byte(i - n) : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqmbybi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (0 - (word3(s, op.rb) >> 3)) & 0x1f;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, i >= n ? a.byte(i - n) : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqmbyi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (0 - op.i7u) & 0x1f;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, i >= n ? a.byte(i - n) : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_shlqby(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = word3(s, op.rb) & 0x1f;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, i + n < 16 ? a.byte(i + n) : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_shlqbybi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (word3(s, op.rb) >> 3) & 0x1f;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, i + n < 16 ? a.byte(i + n) : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_shlqbyi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = op.i7u & 0x1f;
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, i + n < 16 ? a.byte(i + n) : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqbi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = word3(s, op.rb) & 0x7;
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		const u32 other = 1 - i;
		out.set_u64(i, (a.u64(i) << n) | (a.u64(other) >> (64 - n)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqmbi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (0 - word3(s, op.rb)) & 0x7;
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		const u32 other = 1 - i;
		out.set_u64(i, (a.u64(i) >> n) | (a.u64(other) << (64 - n)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_shlqbi(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = word3(s, op.rb) & 0x7;
	VReg out;
	out.set_u64(0, (a.u64(0) << n) | (a.u64(1) >> (64 - n)));
	out.set_u64(1, a.u64(1) << n);
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqbii(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = op.i7u & 0x7;
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		const u32 other = 1 - i;
		out.set_u64(i, (a.u64(i) << n) | (a.u64(other) >> (64 - n)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_rotqmbii(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = (0 - op.i7u) & 0x7;
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		const u32 other = 1 - i;
		out.set_u64(i, (a.u64(i) >> n) | (a.u64(other) << (64 - n)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_shiftq_shlqbii(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	const u32 n = op.i7u & 0x7;
	VReg out;
	out.set_u64(0, (a.u64(0) << n) | (a.u64(1) >> (64 - n)));
	out.set_u64(1, a.u64(1) << n);
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_cgt(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).s32(i) > reg(s, op.rb).s32(i) ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_cgth(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).s16(i) > reg(s, op.rb).s16(i) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_cgtb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, static_cast<s8>(reg(s, op.ra).byte(i)) > static_cast<s8>(reg(s, op.rb).byte(i)) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_cgti(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).s32(i) > op.si10 ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_cgthi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).s16(i) > static_cast<s16>(op.si10) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_cgtbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, static_cast<s8>(reg(s, op.ra).byte(i)) > static_cast<s8>(op.i8u) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_clgt(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) > reg(s, op.rb).u32(i) ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_clgth(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) > reg(s, op.rb).u16(i) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_clgtb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) > reg(s, op.rb).byte(i) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_clgti(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) > static_cast<u32>(op.si10) ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_clgthi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) > static_cast<u16>(op.si10) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_clgtbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) > static_cast<u8>(op.i8u) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_ceq(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).u32(i) == reg(s, op.rb).u32(i) ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_ceqh(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) == reg(s, op.rb).u16(i) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_ceqb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) == reg(s, op.rb).byte(i) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_ceqi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.ra).s32(i) == op.si10 ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_ceqhi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, reg(s, op.ra).u16(i) == static_cast<u16>(op.si10) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_compare_ceqbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, reg(s, op.ra).byte(i) == static_cast<u8>(op.i8u) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_halt_hgt(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.ra).s32(3) > reg(s, op.rb).s32(3))
	{
		s.halted = true;
		s.halted_by_halt = true;
	}
	return true;
}

bool op_halt_hgti(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.ra).s32(3) > op.si10)
	{
		s.halted = true;
		s.halted_by_halt = true;
	}
	return true;
}

bool op_halt_hlgt(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.ra).u32(3) > reg(s, op.rb).u32(3))
	{
		s.halted = true;
		s.halted_by_halt = true;
	}
	return true;
}

bool op_halt_hlgti(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.ra).u32(3) > static_cast<u32>(op.si10))
	{
		s.halted = true;
		s.halted_by_halt = true;
	}
	return true;
}

bool op_halt_heq(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.ra).s32(3) == reg(s, op.rb).s32(3))
	{
		s.halted = true;
		s.halted_by_halt = true;
	}
	return true;
}

bool op_halt_heqi(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.ra).s32(3) == op.si10)
	{
		s.halted = true;
		s.halted_by_halt = true;
	}
	return true;
}

bool op_spr_mfspr(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt).clear();
	return true;
}

bool op_spr_mtspr(SpuState&, const SpuInstruction&)
{
	return true;
}

bool op_chan_rdch(SpuState& s, const SpuInstruction& op)
{
	if (op.ra == spuch::EVENT_STAT)
	{
		if (!spu_event_stat_pending(s))
		{
			s.set_channel_wait(SpuChannelWaitKind::EventStat);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::EventStat);
	}
	else if (op.ra == spuch::IN_MAILBOX)
	{
		if (s.in_mbox_count == 0)
		{
			s.set_channel_wait(SpuChannelWaitKind::InMailbox);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::InMailbox);
	}
	else if (op.ra == spuch::SIG_NOTIFY_1)
	{
		if (!s.sig_notify_1_ready)
		{
			s.set_channel_wait(SpuChannelWaitKind::SigNotify1);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::SigNotify1);
	}
	else if (op.ra == spuch::SIG_NOTIFY_2)
	{
		if (!s.sig_notify_2_ready)
		{
			s.set_channel_wait(SpuChannelWaitKind::SigNotify2);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::SigNotify2);
	}
	else if (op.ra == spuch::MFC_RD_TAG_STAT)
	{
		spu_progress_mfc(s);
		if (deliver_interrupt_internal(s, s.pc + 4))
		{
			return false;
		}
		if (!s.mfc_tag_stat_valid)
		{
			s.set_channel_wait(SpuChannelWaitKind::TagStat);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::TagStat);
	}
	else if (op.ra == spuch::MFC_RD_LIST_STALL)
	{
		spu_progress_mfc(s);
		if (deliver_interrupt_internal(s, s.pc + 4))
		{
			return false;
		}
		if (!s.mfc_stall_stat_valid)
		{
			s.set_channel_wait(SpuChannelWaitKind::ListStall);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::ListStall);
	}
	else if (op.ra == spuch::MFC_RD_ATOMIC_STAT)
	{
		spu_progress_mfc(s);
		if (deliver_interrupt_internal(s, s.pc + 4))
		{
			return false;
		}
		if (!s.mfc_atomic_stat_valid)
		{
			s.set_channel_wait(SpuChannelWaitKind::AtomicStat);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::AtomicStat);
	}
	reg(s, op.rt) = VReg::from32r(spu_read_channel(s, op.ra));
	return true;
}

bool op_chan_wrch(SpuState& s, const SpuInstruction& op)
{
	if (op.ra == spuch::MFC_CMD && s.mfc_size + spu_pending_mfc_count(s) >= s.mfc_queue.size())
	{
		s.set_channel_wait(SpuChannelWaitKind::MfcCmd);
		return false;
	}
	if (op.ra == spuch::OUT_MAILBOX)
	{
		if (s.out_mbox_count != 0)
		{
			s.set_channel_wait(SpuChannelWaitKind::OutMailbox);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::OutMailbox);
	}
	else if (op.ra == spuch::OUT_INTR_MAILBOX)
	{
		if (s.out_intr_mbox_count != 0)
		{
			s.set_channel_wait(SpuChannelWaitKind::OutIntrMailbox);
			return false;
		}
		s.clear_channel_wait(SpuChannelWaitKind::OutIntrMailbox);
	}
	const bool event_redispatch = op.ra == spuch::EVENT_MASK_W || op.ra == spuch::EVENT_ACK ||
	                              op.ra == spuch::MFC_CMD || op.ra == spuch::MFC_WR_LIST_STALL_ACK;
	spu_write_channel(s, op.ra, reg(s, op.rt).u32(3));
	if (event_redispatch && !s.halted && deliver_interrupt_internal(s, s.pc + 4))
	{
		return false;
	}
	return true;
}

bool op_chan_rchcnt(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt) = VReg::from32r(spu_channel_count(s, op.ra));
	return true;
}

bool op_flow_brz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u32(3) == 0)
	{
		s.pc = spu_branch_target(s.pc, op.i16u);
		return false;
	}
	return true;
}

bool op_flow_brnz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u32(3) != 0)
	{
		s.pc = spu_branch_target(s.pc, op.i16u);
		return false;
	}
	return true;
}

bool op_flow_brhz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u16(6) == 0)
	{
		s.pc = spu_branch_target(s.pc, op.i16u);
		return false;
	}
	return true;
}

bool op_flow_brhnz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u16(6) != 0)
	{
		s.pc = spu_branch_target(s.pc, op.i16u);
		return false;
	}
	return true;
}

bool op_flow_bra(SpuState& s, const SpuInstruction& op)
{
	s.pc = spu_branch_target(0, op.i16u);
	return false;
}

bool op_flow_br(SpuState& s, const SpuInstruction& op)
{
	s.pc = spu_branch_target(s.pc, op.i16u);
	return false;
}

bool op_flow_brasl(SpuState& s, const SpuInstruction& op)
{
	const u32 target = spu_branch_target(0, op.i16u);
	reg(s, op.rt) = VReg::from32r(spu_branch_target(s.pc + 4));
	s.pc = target;
	return false;
}

bool op_flow_brsl(SpuState& s, const SpuInstruction& op)
{
	const u32 target = spu_branch_target(s.pc, op.i16u);
	reg(s, op.rt) = VReg::from32r(spu_branch_target(s.pc + 4));
	s.pc = target;
	return false;
}

bool op_flow_biz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u32(3) == 0)
	{
		s.pc = spu_branch_target(word3(s, op.ra));
		set_interrupt_status(s, op);
		return false;
	}
	return true;
}

bool op_flow_binz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u32(3) != 0)
	{
		s.pc = spu_branch_target(word3(s, op.ra));
		set_interrupt_status(s, op);
		return false;
	}
	return true;
}

bool op_flow_bihz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u16(6) == 0)
	{
		s.pc = spu_branch_target(word3(s, op.ra));
		set_interrupt_status(s, op);
		return false;
	}
	return true;
}

bool op_flow_bihnz(SpuState& s, const SpuInstruction& op)
{
	if (reg(s, op.rt).u16(6) != 0)
	{
		s.pc = spu_branch_target(word3(s, op.ra));
		set_interrupt_status(s, op);
		return false;
	}
	return true;
}

bool op_flow_bi(SpuState& s, const SpuInstruction& op)
{
	s.pc = spu_branch_target(word3(s, op.ra));
	set_interrupt_status(s, op);
	return false;
}

bool op_flow_bisl(SpuState& s, const SpuInstruction& op)
{
	const u32 target = spu_branch_target(word3(s, op.ra));
	reg(s, op.rt) = VReg::from32r(spu_branch_target(s.pc + 4));
	s.pc = target;
	set_interrupt_status(s, op);
	return false;
}

bool op_flow_bisled(SpuState& s, const SpuInstruction& op)
{
	const u32 target = spu_branch_target(word3(s, op.ra));
	reg(s, op.rt) = VReg::from32r(spu_branch_target(s.pc + 4));
	if (spu_channel_count(s, spuch::EVENT_STAT) == 0u)
	{
		return true;
	}
	s.pc = target;
	s.trace_spu("event-branch", spuch::EVENT_STAT, target, 1u);
	set_interrupt_status(s, op);
	return false;
}

bool op_flow_iret(SpuState& s, const SpuInstruction& op)
{
	s.pc = s.srr0;
	s.trace_spu("interrupt-return", 0u, s.srr0, 1u);
	set_interrupt_status(s, op);
	return false;
}

bool op_loadstore_stqx(SpuState& s, const SpuInstruction& op)
{
	const u32 a = (reg(s, op.ra).u32(3) + reg(s, op.rb).u32(3)) & spu_ls_quad_mask;
	s.ls.write_quad(a, reg(s, op.rt));
	return true;
}

bool op_loadstore_lqx(SpuState& s, const SpuInstruction& op)
{
	const u32 a = (reg(s, op.ra).u32(3) + reg(s, op.rb).u32(3)) & spu_ls_quad_mask;
	reg(s, op.rt) = s.ls.read_quad(a);
	return true;
}

bool op_loadstore_stqd(SpuState& s, const SpuInstruction& op)
{
	const u32 a = (reg(s, op.ra).s32(3) + (op.si10 * 16)) & spu_ls_quad_mask;
	s.ls.write_quad(a, reg(s, op.rt));
	return true;
}

bool op_loadstore_lqd(SpuState& s, const SpuInstruction& op)
{
	const u32 a = (reg(s, op.ra).s32(3) + (op.si10 * 16)) & spu_ls_quad_mask;
	reg(s, op.rt) = s.ls.read_quad(a);
	return true;
}

bool op_loadstore_stqa(SpuState& s, const SpuInstruction& op)
{
	s.ls.write_quad(spu_ls_target(0, op.i16u), reg(s, op.rt));
	return true;
}

bool op_loadstore_lqa(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt) = s.ls.read_quad(spu_ls_target(0, op.i16u));
	return true;
}

bool op_loadstore_stqr(SpuState& s, const SpuInstruction& op)
{
	s.ls.write_quad(spu_ls_target(s.pc, op.i16u), reg(s, op.rt));
	return true;
}

bool op_loadstore_lqr(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt) = s.ls.read_quad(spu_ls_target(s.pc, op.i16u));
	return true;
}

bool op_imm_il(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt) = VReg::from32r(static_cast<u32>(op.si16));
	return true;
}

bool op_imm_ilh(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, op.i16u);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_imm_ilhu(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt) = VReg::from32r(op.i16u << 16);
	return true;
}

bool op_imm_ila(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt) = VReg::from32r(op.i18u);
	return true;
}

bool op_imm_iohl(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, reg(s, op.rt).u32(i) | op.i16u);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpy(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 a = static_cast<s16>(reg(s, op.ra).u32(i)); // low halfword, signed
		const s32 b = static_cast<s16>(reg(s, op.rb).u32(i));
		out.set_s32(i, a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyu(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i) & 0xffff;
		const u32 b = reg(s, op.rb).u32(i) & 0xffff;
		out.set_u32(i, a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 a = static_cast<s16>(reg(s, op.ra).u32(i));
		const s32 b = static_cast<s16>(op.si10 & 0xffff);
		out.set_s32(i, a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyui(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i) & 0xffff;
		const u32 b = static_cast<u16>(op.si10 & 0xffff);
		out.set_u32(i, a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyh(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active MPYH: low16(hi-hw(ra) * lo-hw(rb)) << 16 (signed operands).
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 a = static_cast<s16>(reg(s, op.ra).u32(i) >> 16);
		const s32 b = static_cast<s16>(reg(s, op.rb).u32(i));
		out.set_u32(i, static_cast<u32>(static_cast<s16>(a * b)) << 16);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyhh(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 a = static_cast<s16>(reg(s, op.ra).u32(i) >> 16);
		const s32 b = static_cast<s16>(reg(s, op.rb).u32(i) >> 16);
		out.set_s32(i, a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyhh_unsigned(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i) >> 16;
		const u32 b = reg(s, op.rb).u32(i) >> 16;
		out.set_u32(i, a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpys(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 product = static_cast<s16>(reg(s, op.ra).u32(i)) * static_cast<s16>(reg(s, op.rb).u32(i));
		out.set_s32(i, static_cast<s16>(static_cast<u32>(product) >> 16));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyhha(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 a = static_cast<s16>(reg(s, op.ra).u32(i) >> 16);
		const s32 b = static_cast<s16>(reg(s, op.rb).u32(i) >> 16);
		out.set_s32(i, reg(s, op.rt).s32(i) + a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpyhhau(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i) >> 16;
		const u32 b = reg(s, op.rb).u32(i) >> 16;
		out.set_u32(i, reg(s, op.rt).u32(i) + a * b);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_multiply_mpya(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active MPYA: rt4 = rc + signed lo-hw products. In the encoder rc
	// occupies the same field as rt (bits 25..31), i.e. op.rt here.
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const s32 a = static_cast<s16>(reg(s, op.ra).u32(i));
		const s32 b = static_cast<s16>(reg(s, op.rb).u32(i));
		out.set_s32(i, reg(s, op.rt).s32(i) + a * b);
	}
	reg(s, op.rt4) = out;
	return true;
}

bool op_byte_absdb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		const u8 a = reg(s, op.ra).byte(i);
		const u8 b = reg(s, op.rb).byte(i);
		out.set_byte(i, a > b ? static_cast<u8>(a - b) : static_cast<u8>(b - a));
	}
	reg(s, op.rt) = out;
	return true;
}

// AVGB: average per byte: (a + b + 1) >> 1.
bool op_byte_avgb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		const u16 a = reg(s, op.ra).byte(i);
		const u16 b = reg(s, op.rb).byte(i);
		out.set_byte(i, static_cast<u8>((a + b + 1) >> 1));
	}
	reg(s, op.rt) = out;
	return true;
}

// SUMB: per 16-bit halfword: sum of the two bytes above it (bytes 2i, 2i+1) in
// the corresponding source register. RPCS3 computes bytes-in-halfword sums.
bool op_byte_sumb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		const u16 a = u16(reg(s, op.ra).byte(2 * i)) + u16(reg(s, op.ra).byte(2 * i + 1));
		const u16 b = u16(reg(s, op.rb).byte(2 * i)) + u16(reg(s, op.rb).byte(2 * i + 1));
		out.set_u16(i, static_cast<u16>(a + b));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_byte_clz(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, std::countl_zero(reg(s, op.ra).u32(i)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_byte_cntb(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, static_cast<u8>(std::popcount<u8>(reg(s, op.ra).byte(i))));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_byte_xsbh(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, static_cast<u16>(static_cast<s16>(static_cast<s8>(reg(s, op.ra).byte(2 * i)))));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_byte_xshw(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, static_cast<u32>(static_cast<s32>(static_cast<s16>(reg(s, op.ra).u32(i)))));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_byte_xswd(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	out.set_s64(0, reg(s, op.ra).s32(0));
	out.set_s64(1, reg(s, op.ra).s32(2));
	reg(s, op.rt) = out;
	return true;
}

bool op_gather_gb(SpuState& s, const SpuInstruction& op)
{
	u32 r = 0;
	for (unsigned i = 0; i < 4; i++)
	{
		r |= (reg(s, op.ra).u32(i) & 0x80000000u) ? (1u << i) : 0;
	}
	reg(s, op.rt) = VReg::from32r(r);
	return true;
}

bool op_gather_gbh(SpuState& s, const SpuInstruction& op)
{
	u32 r = 0;
	for (unsigned i = 0; i < 8; i++)
	{
		r |= (reg(s, op.ra).u16(i) & 0x8000u) ? (1u << i) : 0;
	}
	reg(s, op.rt) = VReg::from32r(r);
	return true;
}

bool op_gather_gbb(SpuState& s, const SpuInstruction& op)
{
	u32 r = 0;
	for (unsigned i = 0; i < 16; i++)
	{
		r |= (reg(s, op.ra).byte(i) & 0x80u) ? (1u << i) : 0;
	}
	reg(s, op.rt) = VReg::from32r(r);
	return true;
}

bool op_gather_fsm(SpuState& s, const SpuInstruction& op)
{
	const u32 mask = reg(s, op.ra).u32(3);
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_u32(i, (mask & (1u << i)) ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_gather_fsmh(SpuState& s, const SpuInstruction& op)
{
	const u32 mask = reg(s, op.ra).u32(3);
	VReg out;
	for (unsigned i = 0; i < 8; i++)
	{
		out.set_u16(i, (mask & (1u << i)) ? 0xFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_gather_fsmb(SpuState& s, const SpuInstruction& op)
{
	const u32 mask = reg(s, op.ra).u32(3);
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, (mask & (1u << i)) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_gather_fsmbi(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		out.set_byte(i, (op.i16u & (1u << i)) ? 0xFF : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_selb(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active SELB: rt4 = (rc & rb) | (ra & ~rc); rc == op.rt field.
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		const u8 c = reg(s, op.rt).byte(i);
		out.set_byte(i, (c & reg(s, op.rb).byte(i)) | (~c & reg(s, op.ra).byte(i)));
	}
	reg(s, op.rt4) = out;
	return true;
}

bool op_permute_shufb(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active SHUFB (SPUInterpreter.cpp:1968): index x = 0x1f & ~c into the
	// concatenation {rb[0..15], ra[16..31]}; special byte generated whenever bit
	// 7 of the selector is set (0x80..0xBF -> 0x00, 0xC0..0xDF -> 0xFF,
	// 0xE0..0xFF -> 0x80) via avg(cmp1, cmp2). rc == op.rt field.
	const VReg a = reg(s, op.ra);
	const VReg b = reg(s, op.rb);
	const VReg c = reg(s, op.rt);
	u8 ab[32];
	for (unsigned i = 0; i < 16; i++)
	{
		ab[i] = b.byte(i);
		ab[i + 16] = a.byte(i);
	}
	VReg out;
	for (unsigned i = 0; i < 16; i++)
	{
		const u8 sel = c.byte(i);
		u8 byte = ab[0x1f & static_cast<u8>(~sel)];
		if (static_cast<s8>(sel) < 0)
		{
			const u8 cmp1 = (sel & 0xc0) == 0xc0 ? 0xFF : 0x00;
			const u8 cmp2 = (sel & 0xe0) == 0xc0 ? 0xFF : 0x00;
			byte = static_cast<u8>((static_cast<u16>(cmp1) + static_cast<u16>(cmp2) + 1) >> 1);
		}
		out.set_byte(i, byte);
	}
	reg(s, op.rt4) = out;
	return true;
}

bool op_permute_cbx(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>(~(reg(s, op.rb).u32(3) + reg(s, op.ra).u32(3)) & 0xf);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_byte(static_cast<unsigned>(t), 0x03);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_cbx_d(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>(~(op.i7u + reg(s, op.ra).u32(3)) & 0xf);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_byte(static_cast<unsigned>(t), 0x03);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_chx(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>((~(reg(s, op.rb).u32(3) + reg(s, op.ra).u32(3)) & 0xe) >> 1);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_u16(static_cast<unsigned>(t), 0x0203);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_chx_d(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>((~(op.i7u + reg(s, op.ra).u32(3)) & 0xe) >> 1);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_u16(static_cast<unsigned>(t), 0x0203);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_cwx(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>((~(reg(s, op.rb).u32(3) + reg(s, op.ra).u32(3)) & 0xc) >> 2);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_u32(static_cast<unsigned>(t), 0x00010203);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_cwx_d(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>((~(op.i7u + reg(s, op.ra).u32(3)) & 0xc) >> 2);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_u32(static_cast<unsigned>(t), 0x00010203);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_cdx(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>((~(reg(s, op.rb).u32(3) + reg(s, op.ra).u32(3)) & 0x8) >> 3);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_u64(static_cast<unsigned>(t), 0x0001020304050607ull);
	reg(s, op.rt) = out;
	return true;
}

bool op_permute_cdx_d(SpuState& s, const SpuInstruction& op)
{
	const s32 t = static_cast<s32>((~(op.i7u + reg(s, op.ra).u32(3)) & 0x8) >> 3);
	const VReg base = VReg::from64(0x18191A1B1C1D1E1Full, 0x1011121314151617ull);
	VReg out = base;
	out.set_u64(static_cast<unsigned>(t), 0x0001020304050607ull);
	reg(s, op.rt) = out;
	return true;
}

bool op_logic_orx(SpuState& s, const SpuInstruction& op)
{
	const VReg a = reg(s, op.ra);
	reg(s, op.rt) = VReg::from32r(a.u32(0) | a.u32(1) | a.u32(2) | a.u32(3));
	return true;
}

// ---------------------------------------------------------------------------
// Floating-point (single and double) - active RPCS3 interpreter semantics
// ---------------------------------------------------------------------------

bool op_fp_fa(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_f32(i, reg(s, op.ra).f32(i) + reg(s, op.rb).f32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fs(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_f32(i, reg(s, op.ra).f32(i) - reg(s, op.rb).f32(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fm(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active FM (SPUInterpreter.cpp:1192). Denormal inputs or denormal
	// results are flushed to +0; extended results keep the xor-of-signs path.
	constexpr u32 all_exp = 0x7f800000;
	constexpr u32 sign_mask = 0x80000000;
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		const u32 b = reg(s, op.rb).u32(i);
		const bool denorm_operand = (a & all_exp) == 0 || (b & all_exp) == 0;

		const float primary = f32_bits(a) * f32_bits(b);
		const u32 primary_bits = bits_of(primary);

		const bool denorm_result = (primary_bits & all_exp) == 0;
		const u32 flushed = (denorm_result || denorm_operand) ? 0 : primary_bits;

		const bool nan_check = (primary_bits & all_exp) == all_exp;
		const u32 sign = (a & sign_mask) ^ (b & sign_mask);
		const u32 extended = denorm_operand ? 0 : (sign | (primary_bits & ~sign_mask));

		out.set_u32(i, nan_check ? extended : flushed);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fma(SpuState& s, const SpuInstruction& op)
{
	constexpr u32 all_exp = 0x7f800000;
	VReg out;
	const VReg ra = reg(s, op.ra);
	const VReg rb = reg(s, op.rb);
	const VReg rc = reg(s, op.rt); // 4-op c register == op.rt field
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = ((ra.u32(i) & all_exp) == all_exp) ? 0 : ra.u32(i);
		const u32 b = ((rb.u32(i) & all_exp) == all_exp) ? 0 : rb.u32(i);
		out.set_f32(i, f32_bits(a) * f32_bits(b) + rc.f32(i));
	}
	reg(s, op.rt4) = out;
	return true;
}

bool op_fp_fms(SpuState& s, const SpuInstruction& op)
{
	constexpr u32 all_exp = 0x7f800000;
	VReg out;
	const VReg ra = reg(s, op.ra);
	const VReg rb = reg(s, op.rb);
	const VReg rc = reg(s, op.rt); // 4-op c register == op.rt field
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = ((ra.u32(i) & all_exp) == all_exp) ? 0 : ra.u32(i);
		const u32 b = ((rb.u32(i) & all_exp) == all_exp) ? 0 : rb.u32(i);
		out.set_f32(i, f32_bits(a) * f32_bits(b) - rc.f32(i));
	}
	reg(s, op.rt4) = out;
	return true;
}

bool op_fp_fnms(SpuState& s, const SpuInstruction& op)
{
	constexpr u32 all_exp = 0x7f800000;
	VReg out;
	const VReg ra = reg(s, op.ra);
	const VReg rb = reg(s, op.rb);
	const VReg rc = reg(s, op.rt); // 4-op c register == op.rt field
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = ((ra.u32(i) & all_exp) == all_exp) ? 0 : ra.u32(i);
		const u32 b = ((rb.u32(i) & all_exp) == all_exp) ? 0 : rb.u32(i);
		out.set_f32(i, rc.f32(i) - f32_bits(a) * f32_bits(b));
	}
	reg(s, op.rt4) = out;
	return true;
}

bool op_fp_fcgt(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active FCGT (SPUInterpreter.cpp:1131): extended (exp==255) operands
	// are "lowered" to exponent 0xFE (uniform 0x00800000 off), denormals flush to
	// +0, then compare final_b < final_a.
	constexpr u32 all_exp = 0x7f800000;
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		const u32 b = reg(s, op.rb).u32(i);
		const bool ext_a = hexp(a) == 255;
		const bool ext_b = hexp(b) == 255;
		const u32 af = ext_a ? (a & ~0x00800000u) : a;
		const u32 bf = ext_b ? (b & ~0x00800000u) : b;
		const u32 a_final = (a & all_exp) == 0 ? 0 : af;
		const u32 b_final = (b & all_exp) == 0 ? 0 : bf;
		const bool pass = f32_bits(b_final) < f32_bits(a_final);
		out.set_u32(i, pass ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fcmgt(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active FCMGT (SPUInterpreter.cpp:1237): flush denormals to +0, compare
	// magnitudes, and force true when a is extended but b is not.
	constexpr u32 all_exp = 0x7f800000;
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		const u32 b = reg(s, op.rb).u32(i);
		const bool ext_a = hexp(a) == 255;
		const bool ext_b = hexp(b) == 255;
		const u32 final_a = (a & all_exp) == 0 ? 0 : (a & 0x7FFFFFFFu);
		const u32 final_b = (b & all_exp) == 0 ? 0 : (b & 0x7FFFFFFFu);
		const bool comparison = f32_bits(final_b) < f32_bits(final_a);
		const bool pass = comparison || (ext_a && !ext_b);
		out.set_u32(i, pass ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fceq(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active FCEQ: _mm_cmpeq_ps (IEEE equality; -0 == +0, NaN never equal).
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const bool pass = f32_bits(reg(s, op.ra).u32(i)) == f32_bits(reg(s, op.rb).u32(i));
		out.set_u32(i, pass ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fcmeq(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active FCMEQ: sign bits cleared, then _mm_cmpeq_ps.
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i) & 0x7FFFFFFFu;
		const u32 b = reg(s, op.rb).u32(i) & 0x7FFFFFFFu;
		const bool pass = f32_bits(a) == f32_bits(b);
		out.set_u32(i, pass ? 0xFFFFFFFFu : 0);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_rest(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		out.set_u32(i, spu_frest_fraction_lut[(a >> 18) & 0x1f] | spu_frest_exponent_lut[(a >> 23) & 0xff] | (a & 0x80000000u));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_rsqest(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		out.set_u32(i, spu_frsqest_fraction_lut[(a >> 18) & 0x3f] | spu_frsqest_exponent_lut[(a >> 23) & 0xff]);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fi(SpuState& s, const SpuInstruction& op)
{
	constexpr u32 mask_se = 0xff800000;
	constexpr u32 mask_bf = 0x007ffc00;
	constexpr u32 mask_sf = 0x000003ff;
	constexpr u32 mask_yf = 0x0007ffff;
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i);
		const u32 b = reg(s, op.rb).u32(i);
		const float base = f32_bits((b & mask_bf) | 0x3f800000u);
		const float step = static_cast<float>(static_cast<s32>(b & mask_sf)) * std::exp2(-13.0f);
		const float y = static_cast<float>(static_cast<s32>(a & mask_yf)) * std::exp2(-19.0f);
		const u32 frac = bits_of(base - step * y);
		out.set_u32(i, (b & mask_se) | (frac & ~mask_se));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_cflts(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const float scaled = reg(s, op.ra).f32(i) * spu_scale_value(static_cast<u32>(173 - static_cast<s32>(op.i8u)));
		u32 t = cvtt_s32(scaled);
		if (scaled >= 2147483648.0f)
		{
			t ^= 0xFFFFFFFFu;
		}
		out.set_u32(i, t);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_cfltu(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const float scaled = reg(s, op.ra).f32(i) * spu_scale_value(static_cast<u32>(173 - static_cast<s32>(op.i8u)));
		const float scaled1 = scaled > 0.0f ? scaled : 0.0f;
		const float scaled2 = (scaled1 >= 2147483648.0f) ? (scaled1 - 2147483648.0f) : 0.0f;
		u32 r = cvtt_s32(scaled1) | cvtt_s32(scaled2);
		if (scaled1 >= 4294967296.0f)
		{
			r = 0xFFFFFFFFu;
		}
		out.set_u32(i, r);
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_csflt(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		out.set_f32(i, static_cast<float>(reg(s, op.ra).s32(i)) * spu_scale_value(op.i8u));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_cuflt(SpuState& s, const SpuInstruction& op)
{
	// RPCS3 active-path parity: converts a&0x7fffffff; documented deviation from
	// the ISA for inputs with bit 31 set.
	VReg out;
	for (unsigned i = 0; i < 4; i++)
	{
		const u32 a = reg(s, op.ra).u32(i) & 0x7FFFFFFFu;
		out.set_f32(i, static_cast<float>(a) * spu_scale_value(op.i8u));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fesd(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	out.set_f64(0, static_cast<double>(reg(s, op.ra).f32(1)));
	out.set_f64(1, static_cast<double>(reg(s, op.ra).f32(3)));
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_frds(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	out.set_f32(1, static_cast<float>(reg(s, op.ra).f64(0)));
	out.set_f32(3, static_cast<float>(reg(s, op.ra).f64(1)));
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfa(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, reg(s, op.ra).f64(i) + reg(s, op.rb).f64(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfs(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, reg(s, op.ra).f64(i) - reg(s, op.rb).f64(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfm(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, reg(s, op.ra).f64(i) * reg(s, op.rb).f64(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfma(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, reg(s, op.ra).f64(i) * reg(s, op.rb).f64(i) + reg(s, op.rt).f64(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfms(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, reg(s, op.ra).f64(i) * reg(s, op.rb).f64(i) - reg(s, op.rt).f64(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfnma(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, -(reg(s, op.ra).f64(i) * reg(s, op.rb).f64(i) + reg(s, op.rt).f64(i)));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_dfmns(SpuState& s, const SpuInstruction& op)
{
	VReg out;
	for (unsigned i = 0; i < 2; i++)
	{
		out.set_f64(i, reg(s, op.rt).f64(i) - reg(s, op.ra).f64(i) * reg(s, op.rb).f64(i));
	}
	reg(s, op.rt) = out;
	return true;
}

bool op_fp_fscrrd(SpuState& s, const SpuInstruction& op)
{
	reg(s, op.rt).clear();
	return true;
}

bool op_fp_fscrwr(SpuState&, const SpuInstruction&)
{
	return true;
}

// ---------------------------------------------------------------------------
// Dispatcher
// ---------------------------------------------------------------------------

bool invalid(SpuState& s, const SpuInstruction& op)
{
	s.illegal = true;
	s.illegal_pc = s.pc;
	s.halted = true;
	s.halted_by_halt = true;
	return false;
}

using handler_t = bool (*)(SpuState&, const SpuInstruction&);

// clang-format off
#define CASE(op) case SpuOpcode::op: return op_##op(s, op)
#define CASE2(name, fn) case SpuOpcode::name: return fn(s, op)
#define CASE_FLOW(name) case SpuOpcode::name: return op_##name(s, op)

bool dispatch(SpuState& s, const SpuInstruction& op)
{
	switch (op.op)
	{
		CASE2(STOP, op_system_stop);
		CASE2(STOPD, op_system_stopd);
		CASE2(SYSCALL, op_syscall);
		CASE2(LNOP, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(NOP, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(SYNC, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(DSYNC, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(HBR, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(HBRA, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(HBRR, [](SpuState&, const SpuInstruction&) { return true; });
		CASE2(MFSPR, op_spr_mfspr);
		CASE2(MTSPR, op_spr_mtspr);
		CASE2(RDCH, op_chan_rdch);
		CASE2(WRCH, op_chan_wrch);
		CASE2(RCHCNT, op_chan_rchcnt);
		CASE2(A, op_arith_a); CASE2(AH, op_arith_ah); CASE2(AI, op_arith_ai); CASE2(AHI, op_arith_ahi);
		CASE2(SF, op_arith_sf); CASE2(SFH, op_arith_sfh); CASE2(SFI, op_arith_sfi); CASE2(SFHI, op_arith_sfhi);
		CASE2(ADDX, op_arith_addx); CASE2(SFX, op_arith_sfx);
		CASE2(CG, op_arith_cg); CASE2(CGX, op_arith_cgx);
		CASE2(BG, op_arith_bg); CASE2(BGX, op_arith_bgx);
		CASE2(AND, op_logic_and); CASE2(OR, op_logic_or); CASE2(XOR, op_logic_xor);
		CASE2(NAND, op_logic_nand); CASE2(NOR, op_logic_nor); CASE2(EQV, op_logic_eqv);
		CASE2(ANDC, op_logic_andc); CASE2(ORC, op_logic_orc);
		CASE2(ANDI, op_logic_andi); CASE2(ANDHI, op_logic_andhi); CASE2(ANDBI, op_logic_andbi);
		CASE2(ORI, op_logic_ori); CASE2(ORHI, op_logic_orhi); CASE2(ORBI, op_logic_orbi);
		CASE2(XORI, op_logic_xori); CASE2(XORHI, op_logic_xorhi); CASE2(XORBI, op_logic_xorbi);
		CASE2(ORX, op_logic_orx);
		CASE2(ROT, op_shift_rot); CASE2(ROTM, op_shift_rotm); CASE2(ROTMA, op_shift_rotma); CASE2(SHL, op_shift_shl);
		CASE2(ROTH, op_shift_roth); CASE2(ROTHM, op_shift_rothm); CASE2(ROTMAH, op_shift_rotmah); CASE2(SHLH, op_shift_shlh);
		CASE2(ROTI, op_shift_roti); CASE2(ROTMI, op_shift_rotmi); CASE2(ROTMAI, op_shift_rotmai); CASE2(SHLI, op_shift_shli);
		CASE2(ROTHI, op_shift_rothi); CASE2(ROTHMI, op_shift_rothmi); CASE2(ROTMAHI, op_shift_rotmahi); CASE2(SHLHI, op_shift_shlhi);
		CASE2(ROTQBY, op_shiftq_rotqby); CASE2(ROTQBYBI, op_shiftq_rotqbybi); CASE2(ROTQBYI, op_shiftq_rotqbyi);
		CASE2(ROTQMBY, op_shiftq_rotqmby); CASE2(ROTQMBYBI, op_shiftq_rotqmbybi); CASE2(ROTQMBYI, op_shiftq_rotqmbyi);
		CASE2(SHLQBY, op_shiftq_shlqby); CASE2(SHLQBYBI, op_shiftq_shlqbybi); CASE2(SHLQBYI, op_shiftq_shlqbyi);
		CASE2(ROTQBI, op_shiftq_rotqbi); CASE2(ROTQMBI, op_shiftq_rotqmbi); CASE2(SHLQBI, op_shiftq_shlqbi);
		CASE2(ROTQBII, op_shiftq_rotqbii); CASE2(ROTQMBII, op_shiftq_rotqmbii); CASE2(SHLQBII, op_shiftq_shlqbii);
		CASE2(CGT, op_compare_cgt); CASE2(CGTH, op_compare_cgth); CASE2(CGTB, op_compare_cgtb);
		CASE2(CGTI, op_compare_cgti); CASE2(CGTHI, op_compare_cgthi); CASE2(CGTBI, op_compare_cgtbi);
		CASE2(CLGT, op_compare_clgt); CASE2(CLGTH, op_compare_clgth); CASE2(CLGTB, op_compare_clgtb);
		CASE2(CLGTI, op_compare_clgti); CASE2(CLGTHI, op_compare_clgthi); CASE2(CLGTBI, op_compare_clgtbi);
		CASE2(CEQ, op_compare_ceq); CASE2(CEQH, op_compare_ceqh); CASE2(CEQB, op_compare_ceqb);
		CASE2(CEQI, op_compare_ceqi); CASE2(CEQHI, op_compare_ceqhi); CASE2(CEQBI, op_compare_ceqbi);
		CASE2(HGT, op_halt_hgt); CASE2(HGTI, op_halt_hgti);
		CASE2(HLGT, op_halt_hlgt); CASE2(HLGTI, op_halt_hlgti);
		CASE2(HEQ, op_halt_heq); CASE2(HEQI, op_halt_heqi);
		CASE2(BRZ, op_flow_brz); CASE2(BRNZ, op_flow_brnz);
		CASE2(BRHZ, op_flow_brhz); CASE2(BRHNZ, op_flow_brhnz);
		CASE2(BRA, op_flow_bra); CASE2(BR, op_flow_br);
		CASE2(BRASL, op_flow_brasl); CASE2(BRSL, op_flow_brsl);
		CASE2(BIZ, op_flow_biz); CASE2(BINZ, op_flow_binz);
		CASE2(BIHZ, op_flow_bihz); CASE2(BIHNZ, op_flow_bihnz);
		CASE2(BI, op_flow_bi); CASE2(BISL, op_flow_bisl);
		CASE2(BISLED, op_flow_bisled); CASE2(IRET, op_flow_iret);
		CASE2(STQX, op_loadstore_stqx); CASE2(LQX, op_loadstore_lqx);
		CASE2(STQD, op_loadstore_stqd); CASE2(LQD, op_loadstore_lqd);
		CASE2(STQA, op_loadstore_stqa); CASE2(LQA, op_loadstore_lqa);
		CASE2(STQR, op_loadstore_stqr); CASE2(LQR, op_loadstore_lqr);
		CASE2(IL, op_imm_il); CASE2(ILH, op_imm_ilh); CASE2(ILHU, op_imm_ilhu);
		CASE2(ILA, op_imm_ila); CASE2(IOHL, op_imm_iohl);
		CASE2(MPY, op_multiply_mpy); CASE2(MPYU, op_multiply_mpyu);
		CASE2(MPYI, op_multiply_mpyi); CASE2(MPYUI, op_multiply_mpyui);
		CASE2(MPYH, op_multiply_mpyh); CASE2(MPYHH, op_multiply_mpyhh);
		CASE2(MPYHHU, op_multiply_mpyhh_unsigned);
		CASE2(MPYS, op_multiply_mpys);
		CASE2(MPYHHA, op_multiply_mpyhha); CASE2(MPYHHAU, op_multiply_mpyhhau);
		CASE2(MPYA, op_multiply_mpya);
		CASE2(SELB, op_permute_selb); CASE2(SHUFB, op_permute_shufb);
		CASE2(CBX, op_permute_cbx); CASE2(CHX, op_permute_chx);
		CASE2(CWX, op_permute_cwx); CASE2(CDX, op_permute_cdx);
		CASE2(CBD, op_permute_cbx_d); CASE2(CHD, op_permute_chx_d);
		CASE2(CWD, op_permute_cwx_d); CASE2(CDD, op_permute_cdx_d);
		CASE2(GB, op_gather_gb); CASE2(GBH, op_gather_gbh); CASE2(GBB, op_gather_gbb);
		CASE2(FSM, op_gather_fsm); CASE2(FSMH, op_gather_fsmh);
		CASE2(FSMB, op_gather_fsmb); CASE2(FSMBI, op_gather_fsmbi);
		CASE2(ABSDB, op_byte_absdb); CASE2(AVGB, op_byte_avgb); CASE2(SUMB, op_byte_sumb);
		CASE2(CLZ, op_byte_clz); CASE2(CNTB, op_byte_cntb);
		CASE2(XSBH, op_byte_xsbh); CASE2(XSHW, op_byte_xshw); CASE2(XSWD, op_byte_xswd);
		CASE2(FA, op_fp_fa); CASE2(FS, op_fp_fs); CASE2(FM, op_fp_fm);
		CASE2(FMA, op_fp_fma); CASE2(FMS, op_fp_fms); CASE2(FNMS, op_fp_fnms);
		CASE2(FCGT, op_fp_fcgt); CASE2(FCMGT, op_fp_fcmgt);
		CASE2(FCEQ, op_fp_fceq); CASE2(FCMEQ, op_fp_fcmeq);
		CASE2(FREST, op_fp_rest); CASE2(FRSQEST, op_fp_rsqest);
		CASE2(FI, op_fp_fi);
		CASE2(CFLTS, op_fp_cflts); CASE2(CFLTU, op_fp_cfltu);
		CASE2(CSFLT, op_fp_csflt); CASE2(CUFLT, op_fp_cuflt);
		CASE2(FESD, op_fp_fesd); CASE2(FRDS, op_fp_frds);
		CASE2(DFA, op_fp_dfa); CASE2(DFS, op_fp_dfs); CASE2(DFM, op_fp_dfm);
		CASE2(DFMA, op_fp_dfma); CASE2(DFMS, op_fp_dfms);
		CASE2(DFNMA, op_fp_dfnma);
		CASE2(DFNMS, op_fp_dfmns);
		CASE2(FSCRRD, op_fp_fscrrd); CASE2(FSCRWR, op_fp_fscrwr);
		// Unimplemented double-precision compares (fatal in RPCS3)
		CASE2(DFCEQ, invalid); CASE2(DFCMEQ, invalid);
		CASE2(DFCGT, invalid); CASE2(DFCMGT, invalid); CASE2(DFTSV, invalid);
		// clang-format on
	default:
		return invalid(s, op);
	}
}
#undef CASE
#undef CASE2
#undef CASE_FLOW

} // namespace
} // namespace cellforge::spu

namespace cellforge::spu {

bool try_deliver_interrupt(SpuState& s, u32 next_pc)
{
	return deliver_interrupt_internal(s, next_pc);
}

bool spu_try_start(SpuState& state)
{
	if (state.status & kSpuStatusRunning)
	{
		return false;
	}

	state.status = kSpuStatusRunning | (state.status & kSpuStatusIsIsolated);
	state.clear_channel_wait();
	state.stop_requested = false;
	if (state.halted && state.halted_by_stop)
	{
		state.halted = false;
		state.halted_by_stop = false;
	}
	return true;
}

bool spu_try_stop(SpuState& state)
{
	// `if (status_npc.load().status & SPU_STATUS_RUNNING)` guards the whole arm
	// (`RawSPUThread.cpp:396`), so a stop for a stopped SPU is a no-op and must not
	// leave a flag that would stop the *next* run.
	if (!(state.status & kSpuStatusRunning))
	{
		return false;
	}

	state.status &= ~kSpuStatusRunning;
	state.clear_channel_wait();
	state.npc = state.pc | (state.interrupt_enabled ? 1u : 0u);

	// `cpu_flag::stop` stays set until a later `spu_try_start` clears it. Without it
	// `spu_run`'s entry auto-start would resurrect the SPU on the next scheduler
	// slice, which is the "restart without a RunCntl RUN" a guest would observe as
	// the SPU ignoring its stop.
	state.stop_requested = true;
	return true;
}

// The NPC the reference publishes whenever a raw SPU stops:
// `state.npc = pc | +interrupts_enabled` (`SPUThread.cpp:1386`, `:6964`, `:1924`).
//
// Bit 0 is the interrupt-enabled flag, which survives into the register even though
// a *guest* write to `SPU_NPC` is masked with 0x3FFFD and therefore clears it
// (`RawSPUThread.cpp:416`). The mask is on the write path only, so this is
// observable and worth not "tidying up".
u32 publish_npc(const SpuState& state)
{
	return state.pc | (state.interrupt_enabled ? 1u : 0u);
}

bool spu_step(SpuState& state, debug::TraceRecorder* trace, u32 slot)
{
	if (state.halted)
	{
		return false;
	}
	if (state.channel_waiting())
	{
		return false;
	}
	state.memory_fault = false;
	if (state.pc & 3)
	{
		state.illegal = true;
		state.memory_fault = true;
		state.illegal_pc = state.pc;
		state.halted = true;
		state.halted_by_halt = true;
		return false;
	}
	if (state.pc >= spu_ls_size)
	{
		state.illegal = true;
		state.memory_fault = true;
		state.illegal_pc = state.pc;
		state.halted = true;
		state.halted_by_halt = true;
		return false;
	}

	const u32 word = state.ls.read_word(state.pc);
	const SpuInstruction inst = spu_decode(word);
	if (trace != nullptr)
	{
		trace->record(debug::Stream::Spu, state.pc, word, slot, 0);
	}

	// A step is consumed even when the handler halts the thread (STOP, H*) or
	// rewrites `pc` (branches): the caller is responsible for counting. Only
	// fetch-side faults and an already-halted thread return false (i.e. no
	// instruction was fetched).
	if (!dispatch(state, inst))
	{
		return !state.channel_waiting();
	}
	state.pc += 4;
	return true;
}

SpuRunResult spu_run(SpuState& state, u64 max_steps, debug::TraceRecorder* trace,
                     u32 slot)
{
	SpuRunResult result;

	// The reference's thread body does not run while `cpu_flag::stop` is set, and
	// only `try_start` clears it. A RunCntl-stopped SPU therefore stays stopped
	// through any number of scheduler slices, and nothing is republished here -- the
	// stop write already published RUNNING-clear and the NPC (see `spu_try_stop`).
	if (state.stop_requested)
	{
		result.stop_requested = true;
		return result;
	}

	// This batch *is* the thread body, so RUNNING tracks it. Going through
	// `spu_try_start` rather than assigning the bit by hand means the entry here and
	// the `SPU_RunCntl` write cannot drift apart.
	//
	// Skipped when already halted: the reference never runs a stopped thread's body,
	// and starting one only to stop it again would publish a spurious NPC.
	if (!state.halted)
	{
		spu_try_start(state);
	}

	while (true)
	{
		if (state.halted)
		{
			result.halted = true;
			result.signal = state.signal_code;
			if (state.halted_by_stop)
			{
				state.status |= kSpuStatusStoppedByStop;
			}
			else
			{
				state.status |= kSpuStatusStoppedByHalt;
				state.set_class_int_stat(1, int2::kHaltOrStep);
			}
			state.status &= ~kSpuStatusRunning;
			state.npc = publish_npc(state);
			break;
		}
		if (result.steps < max_steps || state.channel_waiting())
		{
			const u32 completed = spu_progress_mfc(state);
			if (completed != 0 && result.steps < max_steps && !state.channel_waiting() &&
			    deliver_interrupt_internal(state, state.pc))
			{
				++result.steps;
				state.advance_timebase();
				continue;
			}
		}
		if (state.channel_waiting())
		{
			result.channel_wait = true;
			break;
		}
		if (result.steps >= max_steps)
		{
			result.step_limit = true;
			// RUNNING deliberately left set. A budget is not a lifecycle event: the
			// SPU has not stopped, so publishing a stop reason here would tell a guest
			// the thread exited when it is merely mid-run and resumable.
			break;
		}
		if (!spu_step(state, trace, slot))
		{
			continue;
		}
		result.steps++;
		state.advance_timebase();
	}
	result.illegal = state.illegal;
	result.memory_fault = state.memory_fault;
	result.illegal_pc = state.illegal_pc;
	result.signal = state.signal_code;
	return result;
}

} // namespace cellforge::spu