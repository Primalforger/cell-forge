#pragma once

#include <cstdint>
#include <cstdlib>

#include "../../src/spu/decoder.h"
#include "../../src/spu/interpreter.h"
#include "../../src/spu/local_store.h"
#include "../../src/spu/spu_types.h"

namespace cellforge::spu {
namespace testutil {

// The 11-bit opcode field for a given named opcode, as `value << magn` in the
// SPU ISA (the decode index used by spu_decode: inst >> 21).
inline u32 opcode_field(SpuOpcode op)
{
	for (const detail::SpuRawOpcode& e : detail::kSpuRawOpcodes)
	{
		if (e.op == op)
		{
			return (e.value << e.magn);
		}
	}
	return 0x7ff;
}

// 3-operand register form: rt = bits 0..6, ra = 7..13, rb = 14..20.
inline u32 enc3(SpuOpcode op, u32 rt, u32 ra, u32 rb)
{
	return (opcode_field(op) << 21) | (rb << 14) | (ra << 7) | rt;
}

// 4-operand form (SELB/SHUFB/MPYA/FMA/FMS/FNMS): the destination rt4 aliases
// the low 7 bits of the decode index; rc sits in the rt position.
inline u32 enc4(SpuOpcode op, u32 rt4, u32 ra, u32 rb, u32 rc)
{
	return (opcode_field(op) << 21) | (rt4 << 21) | (rb << 14) | (ra << 7) | rc;
}

// RI form with only a 16-bit immediate (IL, ILH, ILHU, ILA, IOHL, ...).
inline u32 enc_ri16(SpuOpcode op, u32 rt, u32 imm16)
{
	return (opcode_field(op) << 21) | ((imm16 & 0xffff) << 7) | rt;
}

// Immediate-after-register form (AI, SFI, ANDI, SHLI, CGTI, ...): rt = 0..6,
// ra = 7..13, and `immbits`-wide immediate at bits 14..(13+immbits).
inline u32 enc_rri(SpuOpcode op, u32 rt, u32 ra, u32 imm, unsigned immbits)
{
	const u32 mask = (1u << immbits) - 1;
	return (opcode_field(op) << 21) | ((imm & mask) << 14) | (ra << 7) | rt;
}

// Wide immediate shifted into bits 7..(6+immbits) (ILA i18, and the 16-bit
// forms handled by enc_ri16 below).
inline u32 enc_ri(SpuOpcode op, u32 rt, u32 imm, unsigned immbits)
{
	const u32 mask = (1u << immbits) - 1;
	return (opcode_field(op) << 21) | ((imm & mask) << 7) | rt;
}

// Execute a single instruction fetched from local store offset 0. Resets only
// the program counter and stop flags, preserving the register file and local
// store contents so tests can stage operands before running.
inline void run_inst(SpuState& s, u32 word, u64 steps = 1)
{
	s.halted = false;
	s.illegal = false;
	s.ls.clear();
	s.ls.write_word(0, word);
	s.pc = 0;
	spu_run(s, steps);
}

} // namespace testutil
} // namespace cellforge::spu