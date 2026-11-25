#include "jit.h"

#include "../../ppu/jit/emitter.h"
#include "../interpreter.h"
#include "../mfc.h"

#include <cstdio>
#include <cstring>

// CellForge SPU x64 block translator.
//
// Mirror of the PPU JIT (src/ppu/jit/jit.cpp). The trace builder walks the
// instruction stream from `state.pc` while instructions belong to the inline
// subset (the word/quad core of the interpreter), and emits a single Win64
// function that executes the whole trace against the SpuState spill image
// (state pointer kept in R12). Blocks are cached keyed by start PC and
// re-validated against a hash of their instruction words read from the local
// store, so self-modifying code is picked up on the next lookup. Every
// non-inlined instruction is handled by the interpreter single-step
// (`spu_step`), which keeps `spu_run` and `spu_run_jit` observably identical
// (same step budget, faults, and termination flags).
//
// Endianness: SPU registers live in the spill image big-endian (lane 0 is the
// most significant word), as does the local store. Word-granular arithmetic
// loads a lane, byte-swaps it, computes, byte-swaps back, and stores; pure
// bitwise lane ops (AND/OR/XOR/NOT) and register-vs-register equality are
// byte-order invariant and skip the swaps. Any compare against a host-side
// immediate or a register word rutinely uses swapped loads so the value being
// compared really is the SPU word value. Quad loads/stores are plain 16-byte
// copies (LS and GPRs share the byte order).

#ifdef _WIN32

#include <windows.h>

namespace cellforge::spu {
namespace {

using Emitter = cellforge::ppu::jit::X64Emitter;

// Byte-swap a host u32 so that store_imm32 (which writes native little-endian
// bytes) produces the big-endian byte layout of a register word lane.
static u32 swap32(u32 v)
{
	return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

constexpr int kMaxBlock = 64;
constexpr u64 kFnvBasis = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

// Registers used by the emitted code: 0=RAX, 1=RCX, 2=RDX, 8=R8D.
constexpr int kScrA = 0;
constexpr int kScrB = 1;
constexpr int kScrC = 2;
constexpr int kScrD = 8;

// Byte offset of word lane `lane` inside the register image of `reg`.
constexpr u32 regw(u32 reg, u32 lane)
{
	return jit_off::r + 16 * reg + 4 * lane;
}

// Branch target arithmetic identical to the interpreter's `spu_branch_target`
// (unsigned 16-bit displacement, wraps through the 0x3fffc mask).
constexpr u32 target(const u32 cur, const u32 i16u)
{
	return (cur + (i16u << 2)) & 0x3fffc;
}

// Quadword load/store target (spu_ls_target), incl. the constant-address form.
constexpr u32 ls_target(const u32 cur, const u32 i16u)
{
	return (cur + (i16u << 2)) & 0x3fff0;
}

bool supported_op(SpuOpcode op)
{
	switch (op)
	{
	case SpuOpcode::IL:
	case SpuOpcode::ILH:
	case SpuOpcode::ILHU:
	case SpuOpcode::ILA:
	case SpuOpcode::IOHL:
	case SpuOpcode::AI:
	case SpuOpcode::SFI:
	case SpuOpcode::ANDI:
	case SpuOpcode::ORI:
	case SpuOpcode::XORI:
	case SpuOpcode::CGTI:
	case SpuOpcode::CLGTI:
	case SpuOpcode::CEQI:
	case SpuOpcode::A:
	case SpuOpcode::SF:
	case SpuOpcode::AND:
	case SpuOpcode::OR:
	case SpuOpcode::XOR:
	case SpuOpcode::NAND:
	case SpuOpcode::NOR:
	case SpuOpcode::EQV:
	case SpuOpcode::ANDC:
	case SpuOpcode::ORC:
	case SpuOpcode::CGT:
	case SpuOpcode::CLGT:
	case SpuOpcode::CEQ:
	case SpuOpcode::LQD:
	case SpuOpcode::STQD:
	case SpuOpcode::LQR:
	case SpuOpcode::STQR:
	case SpuOpcode::LQA:
	case SpuOpcode::STQA:
	case SpuOpcode::LQX:
	case SpuOpcode::STQX:
	case SpuOpcode::BR:
	case SpuOpcode::BRA:
	case SpuOpcode::BRSL:
	case SpuOpcode::BRASL:
	case SpuOpcode::BRZ:
	case SpuOpcode::BRNZ:
	case SpuOpcode::BRHZ:
	case SpuOpcode::BRHNZ:
	case SpuOpcode::HGT:
	case SpuOpcode::HLGT:
	case SpuOpcode::HEQ:
	case SpuOpcode::HGTI:
	case SpuOpcode::HLGTI:
	case SpuOpcode::HEQI:
		return true;
	default:
		return false;
	}
}

// Load a host-order u32 (byte-swapped from the big-endian register image) of
// word lane `lane` at `disp`.
void emit_word_load(Emitter& e, int dst, u32 disp)
{
	e.load32(dst, disp);
	e.bswap32(dst);
}

// Store a host-order u32 as the big-endian bytes of word lane at `disp`.
void emit_word_store(Emitter& e, int src, u32 disp)
{
	e.bswap32(src);
	e.store32(src, disp);
}

// ---------------------------------------------------------------------------
// Shared code fragments
// ---------------------------------------------------------------------------

struct CondExitStub
{
	u32 taken_ea = 0;
	u16 steps = 0;
	Emitter::Patch jnz{0};
};

// Merge a 0/1 condition held in the low bit of kScrD into the halted byte and
// exit the block when the thread is now halted. The interpreter's halt-if
// instructions return "fall-through" (pc already advanced), so the exit stub
// reports consumed steps and lets spu_run_jit re-check `halted` at the loop
// top (exactly like `spu_run`).
void emit_halt_exit(Emitter& e, u32 cur_ea, u16 exit_steps, std::vector<CondExitStub>& stubs)
{
	e.load8zx(kScrC, jit_off::halted);
	e.or32(kScrD, kScrC);
	e.store8(kScrD, jit_off::halted);
	e.store8(kScrD, jit_off::halted_by_halt);
	e.test32(kScrD);
	CondExitStub stub;
	stub.taken_ea = cur_ea + 4;
	stub.steps = exit_steps;
	stub.jnz = e.jnz_rel32();
	stubs.push_back(stub);
}

// Write the SPU interrupt enable flag from the instruction's e/d bits
// (interpreter `set_interrupt_status`; applies on indirect branches).
void emit_interrupt_status(Emitter& e, const SpuInstruction& inst)
{
	if (inst.d)
	{
		e.mov32_imm(kScrC, 0);
		e.store8(kScrC, jit_off::interrupt_enabled);
	}
	else if (inst.e)
	{
		e.mov32_imm(kScrC, 1);
		e.store8(kScrC, jit_off::interrupt_enabled);
	}
}

// Copy 16 bytes LS[addr] -> register image `rt` for the quadword load ops.
void emit_quad_copy_ls_to_reg(Emitter& e, const SpuInstruction& inst, int addr_reg)
{
	for (unsigned j = 0; j < 4; j++)
	{
		e.load32_indexed_disp8(kScrB, addr_reg, s8(4 * j));
		e.store32(kScrB, regw(inst.rt, j));
	}
}

// Copy 16 bytes register image `rt` -> LS[addr] for the quadword store ops.
void emit_quad_copy_reg_to_ls(Emitter& e, const SpuInstruction& inst, int addr_reg)
{
	for (unsigned j = 0; j < 4; j++)
	{
		e.load32(kScrB, regw(inst.rt, j));
		e.store32_indexed_disp8(kScrB, addr_reg, s8(4 * j));
	}
}

// ---------------------------------------------------------------------------
// Instruction emission
// ---------------------------------------------------------------------------

void emit_one(Emitter& e, const SpuInstruction& inst, u32 cur_ea, u16 exit_steps,
              std::vector<CondExitStub>& stubs)
{
	// Order-insensitive register-vs-register compare: compare host-order
	// VALUES, so operands must be byte-swapped to compare vs immediates.
	const auto four_lane = [&](auto fn) {
		for (unsigned i = 0; i < 4; i++)
		{
			fn(i);
		}
	};

	switch (inst.op)
	{
	// ---- immediate loads --------------------------------------------------
	case SpuOpcode::IL:
	{
		const u32 v = swap32(static_cast<u32>(static_cast<s16>(static_cast<u16>(inst.i16u))));
		four_lane([&](unsigned i) { e.store_imm32(regw(inst.rt, i), v); });
		break;
	}

	case SpuOpcode::ILH:
	{
		const u32 v = swap32((inst.i16u << 16) | inst.i16u);
		four_lane([&](unsigned i) { e.store_imm32(regw(inst.rt, i), v); });
		break;
	}

	case SpuOpcode::ILHU:
	{
		const u32 v = swap32(inst.i16u << 16);
		four_lane([&](unsigned i) { e.store_imm32(regw(inst.rt, i), v); });
		break;
	}

	case SpuOpcode::ILA:
		four_lane([&](unsigned i) { e.store_imm32(regw(inst.rt, i), swap32(inst.i18u)); });
		break;

	case SpuOpcode::IOHL:
		four_lane([&](unsigned i) {
			const u32 d = regw(inst.rt, i);
			emit_word_load(e, kScrA, d);
			e.or32_imm(kScrA, inst.i16u);
			emit_word_store(e, kScrA, d);
		});
		break;

	// ---- word immediate arithmetic ----------------------------------------
	case SpuOpcode::AI:
	{
		const u32 imm = static_cast<u32>(inst.si10);
		four_lane([&](unsigned i) {
			const u32 d = regw(inst.rt, i);
			emit_word_load(e, kScrA, regw(inst.ra, i));
			e.add32_imm(kScrA, imm);
			emit_word_store(e, kScrA, d);
		});
		break;
	}

	case SpuOpcode::SFI:
	{
		const u32 imm = static_cast<u32>(inst.si10);
		four_lane([&](unsigned i) {
			const u32 d = regw(inst.rt, i);
			e.mov_imm32s(kScrA, imm);
			emit_word_load(e, kScrB, regw(inst.ra, i));
			e.sub32(kScrA, kScrB);
			emit_word_store(e, kScrA, d);
		});
		break;
	}

	case SpuOpcode::ANDI:
	case SpuOpcode::ORI:
	case SpuOpcode::XORI:
	{
		const u32 imm = static_cast<u32>(inst.si10);
		four_lane([&](unsigned i) {
			const u32 d = regw(inst.rt, i);
			emit_word_load(e, kScrA, regw(inst.ra, i));
			switch (inst.op)
			{
			case SpuOpcode::ANDI: e.and32_imm(kScrA, imm); break;
			case SpuOpcode::ORI: e.or32_imm(kScrA, imm); break;
			case SpuOpcode::XORI: e.xor32_imm(kScrA, imm); break;
			default: break;
			}
			emit_word_store(e, kScrA, d);
		});
		break;
	}

	// ---- word immediate compares (mask 0/-1) -------------------------------
	case SpuOpcode::CGTI:
	case SpuOpcode::CLGTI:
	{
		const bool is_unsigned = inst.op == SpuOpcode::CLGTI;
		const u32 imm = static_cast<u32>(inst.si10);
		four_lane([&](unsigned i) {
			emit_word_load(e, kScrA, regw(inst.ra, i));
			e.cmp32_imm(kScrA, imm);
			e.setcc_byte(is_unsigned ? 0x97 : 0x9F, kScrD); // seta / setg
			e.movzx32_8(kScrD, kScrD);
			e.neg32(kScrD);
			e.store32(kScrD, regw(inst.rt, i));
		});
		break;
	}

	case SpuOpcode::CEQI:
	{
		const u32 imm = static_cast<u32>(inst.si10);
		four_lane([&](unsigned i) {
			emit_word_load(e, kScrA, regw(inst.ra, i)); // value vs immediate (bswap!)
			e.cmp32_imm(kScrA, imm);
			e.setcc_byte(0x94, kScrD);                 // sete
			e.movzx32_8(kScrD, kScrD);
			e.neg32(kScrD);
			e.store32(kScrD, regw(inst.rt, i));
		});
		break;
	}

	// ---- register arithmetic / logic --------------------------------------
	case SpuOpcode::A:
		four_lane([&](unsigned i) {
			emit_word_load(e, kScrC, regw(inst.ra, i));
			emit_word_load(e, kScrB, regw(inst.rb, i));
			e.mov32(kScrA, kScrC);
			e.add32(kScrA, kScrB);
			emit_word_store(e, kScrA, regw(inst.rt, i));
		});
		break;

	case SpuOpcode::SF:
		four_lane([&](unsigned i) {
			emit_word_load(e, kScrA, regw(inst.rb, i));
			emit_word_load(e, kScrC, regw(inst.ra, i));
			e.sub32(kScrA, kScrC);
			emit_word_store(e, kScrA, regw(inst.rt, i));
		});
		break;

	case SpuOpcode::AND:
	case SpuOpcode::OR:
	case SpuOpcode::XOR:
	case SpuOpcode::NAND:
	case SpuOpcode::NOR:
	case SpuOpcode::EQV:
	case SpuOpcode::ANDC:
	case SpuOpcode::ORC:
		four_lane([&](unsigned i) {
			// Bitwise lane ops are byte-order invariant (no bswap needed).
			e.load32(kScrA, regw(inst.ra, i));
			e.load32(kScrB, regw(inst.rb, i));
			switch (inst.op)
			{
			case SpuOpcode::AND: e.and32(kScrA, kScrB); break;
			case SpuOpcode::OR: e.or32(kScrA, kScrB); break;
			case SpuOpcode::XOR: e.xor32(kScrA, kScrB); break;
			case SpuOpcode::NAND: e.and32(kScrA, kScrB); e.not32(kScrA); break;
			case SpuOpcode::NOR: e.or32(kScrA, kScrB); e.not32(kScrA); break;
			case SpuOpcode::EQV: e.xor32(kScrA, kScrB); e.not32(kScrA); break;
			case SpuOpcode::ANDC: e.not32(kScrB); e.and32(kScrA, kScrB); break;
			case SpuOpcode::ORC: e.not32(kScrB); e.or32(kScrA, kScrB); break;
			default: break;
			}
			e.store32(kScrA, regw(inst.rt, i));
		});
		break;

	// ---- register compares (mask 0/-1) -------------------------------------
	case SpuOpcode::CGT:
	case SpuOpcode::CLGT:
	{
		const bool is_unsigned = inst.op == SpuOpcode::CLGT;
		four_lane([&](unsigned i) {
			emit_word_load(e, kScrA, regw(inst.ra, i));
			emit_word_load(e, kScrB, regw(inst.rb, i));
			e.cmp32(kScrA, kScrB);
			e.setcc_byte(is_unsigned ? 0x97 : 0x9F, kScrD); // seta / setg
			e.movzx32_8(kScrD, kScrD);
			e.neg32(kScrD);
			e.store32(kScrD, regw(inst.rt, i));
		});
		break;
	}

	case SpuOpcode::CEQ:
		four_lane([&](unsigned i) {
			e.load32(kScrA, regw(inst.ra, i)); // reg-vs-reg == is byte-order invariant
			e.load32(kScrB, regw(inst.rb, i));
			e.cmp32(kScrA, kScrB);
			e.setcc_byte(0x94, kScrD);        // sete
			e.movzx32_8(kScrD, kScrD);
			e.neg32(kScrD);
			e.store32(kScrD, regw(inst.rt, i));
		});
		break;

	// ---- quadword load / store --------------------------------------------
	case SpuOpcode::LQD:
	case SpuOpcode::STQD:
	{
		const u32 off = static_cast<u32>(inst.si10 * 16);
		emit_word_load(e, kScrA, regw(inst.ra, 3)); // s32(3) + si10*16, masked
		e.add32_imm(kScrA, off);
		e.and32_imm(kScrA, 0x3fff0);
		if (inst.op == SpuOpcode::LQD)
		{
			emit_quad_copy_ls_to_reg(e, inst, kScrA);
		}
		else
		{
			emit_quad_copy_reg_to_ls(e, inst, kScrA);
		}
		break;
	}

	case SpuOpcode::LQX:
	case SpuOpcode::STQX:
	{
		emit_word_load(e, kScrA, regw(inst.ra, 3));
		emit_word_load(e, kScrC, regw(inst.rb, 3));
		e.add32(kScrA, kScrC);
		e.and32_imm(kScrA, 0x3fff0);
		if (inst.op == SpuOpcode::LQX)
		{
			emit_quad_copy_ls_to_reg(e, inst, kScrA);
		}
		else
		{
			emit_quad_copy_reg_to_ls(e, inst, kScrA);
		}
		break;
	}

	case SpuOpcode::LQR:
	case SpuOpcode::STQR:
	{
		const u32 addr = ls_target(cur_ea, inst.i16u);
		if (inst.op == SpuOpcode::LQR)
		{
			for (unsigned j = 0; j < 4; j++)
			{
				e.load32(kScrB, jit_off::ls + addr + 4 * j);
				e.store32(kScrB, regw(inst.rt, j));
			}
		}
		else
		{
			for (unsigned j = 0; j < 4; j++)
			{
				e.load32(kScrB, regw(inst.rt, j));
				e.store32(kScrB, jit_off::ls + addr + 4 * j);
			}
		}
		break;
	}

	case SpuOpcode::LQA:
	case SpuOpcode::STQA:
	{
		const u32 addr = (inst.i16u << 2) & 0x3fff0;
		if (inst.op == SpuOpcode::LQA)
		{
			for (unsigned j = 0; j < 4; j++)
			{
				e.load32(kScrB, jit_off::ls + addr + 4 * j);
				e.store32(kScrB, regw(inst.rt, j));
			}
		}
		else
		{
			for (unsigned j = 0; j < 4; j++)
			{
				e.load32(kScrB, regw(inst.rt, j));
				e.store32(kScrB, jit_off::ls + addr + 4 * j);
			}
		}
		break;
	}

	// ---- unconditional branches -------------------------------------------
	case SpuOpcode::BR:
		e.store_imm32(jit_off::pc, target(cur_ea, inst.i16u));
		e.mov_eax_imm32(exit_steps);
		break;

	case SpuOpcode::BRA:
		e.store_imm32(jit_off::pc, target(0, inst.i16u));
		e.mov_eax_imm32(exit_steps);
		break;

	case SpuOpcode::BRSL:
	case SpuOpcode::BRASL:
	{
		const u32 link = swap32((cur_ea + 4) & 0x3fffc);
		for (unsigned i = 0; i < 4; i++)
		{
			e.store_imm32(regw(inst.rt, i), link);
		}
		e.store_imm32(jit_off::pc, target(inst.op == SpuOpcode::BRASL ? 0u : cur_ea, inst.i16u));
		e.mov_eax_imm32(exit_steps);
		break;
	}

	case SpuOpcode::BI:
	case SpuOpcode::BISL:
	{
		emit_interrupt_status(e, inst);
		if (inst.op == SpuOpcode::BISL)
		{
			const u32 link = swap32((cur_ea + 4) & 0x3fffc);
			for (unsigned i = 0; i < 4; i++)
			{
				e.store_imm32(regw(inst.rt, i), link);
			}
		}
		emit_word_load(e, kScrA, regw(inst.ra, 3));
		e.and32_imm(kScrA, 0x3fffc);
		e.store32(kScrA, jit_off::pc);
		e.mov_eax_imm32(exit_steps);
		break;
	}

	case SpuOpcode::IRET:
		emit_interrupt_status(e, inst);
		e.load32(kScrA, jit_off::srr0);
		e.store32(kScrA, jit_off::pc);
		e.mov_eax_imm32(exit_steps);
		break;

	// ---- conditional branches ---------------------------------------------
	case SpuOpcode::BRZ:
	case SpuOpcode::BRNZ:
	case SpuOpcode::BRHZ:
	case SpuOpcode::BRHNZ:
	{
		const bool is_half = inst.op == SpuOpcode::BRHZ || inst.op == SpuOpcode::BRHNZ;
		const bool on_zero = inst.op == SpuOpcode::BRZ || inst.op == SpuOpcode::BRHZ;
		emit_word_load(e, kScrD, regw(inst.rt, 3)); // numeric value of word3
		if (is_half)
		{
			e.shr32_imm(kScrD, 16); // numeric u16(6) = high half of word3
		}
		e.test32(kScrD);
		CondExitStub stub;
		stub.taken_ea = target(cur_ea, inst.i16u);
		stub.steps = exit_steps;
		stub.jnz = on_zero ? e.jz_rel32() : e.jnz_rel32();
		stubs.push_back(stub);
		break;
	}

	// ---- halt-if -----------------------------------------------------------
	case SpuOpcode::HGT:
	case SpuOpcode::HLGT:
	case SpuOpcode::HEQ:
	{
		const bool is_unsigned = inst.op == SpuOpcode::HLGT;
		const u8 cc = inst.op == SpuOpcode::HEQ ? 0x94 : (is_unsigned ? 0x97 : 0x9F);
		if (inst.op == SpuOpcode::HEQ)
		{
			e.load32(kScrA, regw(inst.ra, 3)); // reg-vs-reg == is battern-invariant
			e.load32(kScrB, regw(inst.rb, 3));
		}
		else
		{
			emit_word_load(e, kScrA, regw(inst.ra, 3)); // need byte-swapped values
			emit_word_load(e, kScrB, regw(inst.rb, 3));
		}
		e.cmp32(kScrA, kScrB);
		e.setcc_byte(cc, kScrD);
		e.movzx32_8(kScrD, kScrD);
		emit_halt_exit(e, cur_ea, exit_steps, stubs);
		break;
	}

	case SpuOpcode::HGTI:
	case SpuOpcode::HLGTI:
	case SpuOpcode::HEQI:
	{
		const bool is_unsigned = inst.op == SpuOpcode::HLGTI;
		const u8 cc = inst.op == SpuOpcode::HEQI ? 0x94 : (is_unsigned ? 0x97 : 0x9F);
		emit_word_load(e, kScrA, regw(inst.ra, 3)); // value vs immediate (bswap)
		e.cmp32_imm(kScrA, static_cast<u32>(inst.si10));
		e.setcc_byte(cc, kScrD);
		e.movzx32_8(kScrD, kScrD);
		emit_halt_exit(e, cur_ea, exit_steps, stubs);
		break;
	}

	default:
		break;
	}
}

// ---------------------------------------------------------------------------
// Trace building
// ---------------------------------------------------------------------------

// Traces a block from `start`. On success fills `len/hash/words` and emits the
// executable code into `e`. Returns false if the leading instruction is not
// inlinable (the caller then interpreter-steps that instruction).
bool build_block(const LocalStore& ls, u32 start, u16& out_len, u64& out_hash, u32* out_words,
                 Emitter& e)
{
	e = Emitter{};     // start from a clean buffer
	u32 cur = start;
	int n = 0;
	u64 hash = kFnvBasis;
	bool last_is_b = false;
	std::vector<CondExitStub> stubs;

	e.push_r12();
	e.push_r15();
	e.mov_r12_rcx();
	e.mov_r15_rcx();

	while (n < kMaxBlock)
	{
		const u32 word = ls.read_word(cur);
		const SpuInstruction inst = spu_decode(word);

		if (!supported_op(inst.op))
		{
			if (n == 0)
			{
				return false;
			}
			break;
		}

		emit_one(e, inst, cur, u16(n + 1), stubs);

		out_words[n] = word;
		hash = (hash ^ word) * kFnvPrime;
		n++;
		cur += 4;

		if (inst.op == SpuOpcode::BR || inst.op == SpuOpcode::BRA || inst.op == SpuOpcode::BRSL ||
		    inst.op == SpuOpcode::BRASL || inst.op == SpuOpcode::BI || inst.op == SpuOpcode::BISL ||
		    inst.op == SpuOpcode::IRET)
		{
			last_is_b = true;
			break;
		}
	}

	if (n == 0)
	{
		return false;
	}

	if (!last_is_b)
	{
		// Straight-line / not-taken tail exits at `cur` (pc advanced by n*4).
		e.store_imm32(jit_off::pc, cur);
		e.mov_eax_imm32(u32(n));
	}

	const std::size_t epilogue = e.size();
	e.pop_r15();
	e.pop_r12();
	e.ret();

	for (const CondExitStub& stub : stubs)
	{
		const std::size_t at = e.size();
		e.patch_rel32(stub.jnz, at);
		e.store_imm32(jit_off::pc, stub.taken_ea);
		e.mov_eax_imm32(stub.steps);
		e.patch_rel32(e.jmp_rel32(), epilogue);
	}

	out_len = u16(n);
	out_hash = hash;

	return true;
}

// ---------------------------------------------------------------------------
// Block cache
// ---------------------------------------------------------------------------

constexpr int kSlots = 64;
constexpr std::size_t kSlotBytes = 65536;

struct SlotMeta
{
	bool valid = false;
	bool exec = false;
	u32 start = 0;
	u16 len = 0;
	u64 hash = 0;
	u32 words[kMaxBlock]{};
	u8* code = nullptr;
};

u8* g_pool = nullptr;
SlotMeta g_meta[kSlots];
u32 g_next_slot = 0;

bool ensure_pool()
{
	if (!g_pool)
	{
		g_pool = static_cast<u8*>(
			VirtualAlloc(nullptr, kSlots * kSlotBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
	}
	return g_pool != nullptr;
}

// Publishes freshly written block bytes for execution. The RW -> RX transition
// forces the kernel to purge any stale instruction-side translation for these
// pages (needed under VBS/HVCI, where a plain RWX write is not guaranteed to be
// immediately coherent on the instruction path).
bool publish_slot(SlotMeta& m, const unsigned char* code, std::size_t size)
{
	DWORD old;
	if (m.exec && !VirtualProtect(m.code, kSlotBytes, PAGE_READWRITE, &old))
	{
		return false;
	}
	std::memcpy(m.code, code, size);
	if (!VirtualProtect(m.code, kSlotBytes, PAGE_EXECUTE_READ, &old))
	{
		return false;
	}
	FlushInstructionCache(GetCurrentProcess(), m.code, size);
	m.exec = true;
	return true;
}

// Recompute the block hash over the current local store image; returns 0 when
// any instruction word changed (stale).
u64 rehash(const LocalStore& ls, const u32* words, u16 len, u32 start)
{
	u64 h = kFnvBasis;
	for (u16 i = 0; i < len; i++)
	{
		const u32 word = ls.read_word(start + 4u * i);
		if (word != words[i])
		{
			return 0;
		}
		h = (h ^ word) * kFnvPrime;
	}
	return h;
}

SlotMeta* cache_lookup(const LocalStore& ls, u32 ea)
{
	for (int i = 0; i < kSlots; i++)
	{
		SlotMeta& m = g_meta[i];
		if (!m.valid || m.start != ea)
		{
			continue;
		}
		if (rehash(ls, m.words, m.len, m.start) != m.hash)
		{
			m.valid = false; // stale; treated as a miss
			continue;
		}
		return &m;
	}
	return nullptr;
}

// Builds (or rebuilds) the block starting at `ea`. Returns nullptr when the
// leading instruction is not inlinable or the code cannot be allocated.
SlotMeta* cache_build(const LocalStore& ls, u32 ea)
{
	if (!ensure_pool())
	{
		return nullptr;
	}
	Emitter e;
	u16 len = 0;
	u64 hash = 0;
	u32 words[kMaxBlock]{};
	if (!build_block(ls, ea, len, hash, words, e))
	{
		return nullptr;
	}
	if (e.size() > kSlotBytes)
	{
		return nullptr;
	}
	const u32 slot = g_next_slot++ % kSlots;
	SlotMeta& m = g_meta[slot];
	m.valid = true;
	m.start = ea;
	m.len = len;
	m.hash = hash;
	std::memcpy(m.words, words, sizeof(m.words));
	m.code = g_pool + std::size_t(slot) * kSlotBytes;
	if (!publish_slot(m, e.code.data(), e.size()))
	{
		m.valid = false;
		return nullptr;
	}
	return &m;
}

using BlockFn = u64 (*)(SpuState*);

u64 run_block(const SlotMeta& m, SpuState& state, u64 pre_steps)
{
	auto fn = reinterpret_cast<BlockFn>(reinterpret_cast<void*>(m.code));
	return fn(&state);
}

} // namespace

SpuRunResult spu_run_jit(SpuState& state, u64 max_steps)
{
	SpuRunResult result;

	// Mirrors `spu_run` exactly -- see the lifecycle notes there. `jit.cpp`'s whole
	// contract is that the two run loops agree, so RUNNING, the stop flag, and the
	// status/NPC publication are duplicated deliberately rather than factored out.
	if (state.stop_requested)
	{
		result.stop_requested = true;
		return result;
	}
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
			state.npc = state.pc | (state.interrupt_enabled ? 1u : 0u);
			break;
		}
		if (result.steps < max_steps || state.channel_waiting())
		{
			const u32 completed = spu_progress_mfc(state);
			if (completed != 0 && result.steps < max_steps && !state.channel_waiting() &&
			    try_deliver_interrupt(state, state.pc))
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
			break;
		}
		state.memory_fault = false;
		if (state.pc & 3)
		{
			state.illegal = true;
			state.memory_fault = true;
			state.illegal_pc = state.pc;
			state.halted = true;
			state.halted_by_halt = true;
			result.halted = true;
			state.status |= kSpuStatusStoppedByHalt;
			state.status &= ~kSpuStatusRunning;
			state.npc = state.pc | (state.interrupt_enabled ? 1u : 0u);
			break;
		}
		if (state.pc >= spu_ls_size)
		{
			state.illegal = true;
			state.memory_fault = true;
			state.illegal_pc = state.pc;
			state.halted = true;
			state.halted_by_halt = true;
			result.halted = true;
			state.status |= kSpuStatusStoppedByHalt;
			state.status &= ~kSpuStatusRunning;
			state.npc = state.pc | (state.interrupt_enabled ? 1u : 0u);
			break;
		}

		const u32 ea = state.pc;
		const LocalStore& ls = state.ls;

		if (state.event_mask & spevent::INTR_BUSY_CHECK)
		{
			if (spu_step(state))
			{
				result.steps++;
				state.advance_timebase();
			}
			continue;
		}

		SlotMeta* blk = cache_lookup(ls, ea);
		if (!blk)
		{
			blk = cache_build(ls, ea);
			if (!blk)
			{
				// Leading instruction not inlinable (or allocation failed):
				// fall back to the interpreter for exactly one step.
				if (spu_step(state))
				{
					result.steps++;
					state.advance_timebase();
				}
				continue;
			}
		}

		const u64 remaining = max_steps - result.steps;
		if (blk->len > remaining)
		{
			// The trace would overshoot the per-step budget check, so finish
			// the remaining `remaining` steps with the interpreter instead.
			for (u64 i = 0; i < remaining; i++)
			{
				if (!spu_step(state))
				{
					break;
				}
				result.steps++;
				state.advance_timebase();
			}
			continue;
		}

		const u64 block_steps = run_block(*blk, state, result.steps);
		result.steps += block_steps;
		state.advance_timebase(block_steps);
	}

	result.illegal = state.illegal;
	result.memory_fault = state.memory_fault;
	result.illegal_pc = state.illegal_pc;
	result.signal = state.signal_code;
	return result;
}

} // namespace cellforge::spu

#else // !_WIN32

// Non-Windows builds degrade to the interpreter (the x64 tracer is
// Windows-targeted for now).
namespace cellforge::spu {

SpuRunResult spu_run_jit(SpuState& state, u64 max_steps)
{
	return spu_run(state, max_steps);
}

} // namespace cellforge::spu

#endif