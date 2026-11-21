#include "jit.h"

#include "emitter.h"

#include "../decoder.h"
#include "../../memory/memory_space.h"

#include <cstring>

// CellForge PPU x64 block translator.
//
// The trace builder walks the instruction stream from `state.nia` while
// instructions belong to the small inline subset, and emits a single Win64
// function that executes the whole trace against the PpuState spill image
// (state pointer kept in R12). Blocks are cached keyed by start EA and
// re-validated against a hash of their instruction words so self-modifying
// code is picked up on the next lookup. Every non-inlined instruction is
// handled by the interpreter single-step (`ppu_step`), which keeps `ppu_run`
// and `ppu_run_jit` observably identical (same step budget, faults, and
// termination flags).

#ifdef _WIN32

#include <windows.h>

namespace cellforge::ppu {
namespace {

using memory::MemorySpace;

constexpr int kMaxBlock = 64;
constexpr u64 kFnvBasis = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

// Registers used by the emitted code: 0=RAX, 1=RCX, 2=RDX, 8=R8D.
constexpr int kScrA = 0;
constexpr int kScrB = 1;
constexpr int kScrC = 2;
constexpr int kScrD = 8;

bool supported_op(PpuOpcode op)
{
	switch (op)
	{
	case PpuOpcode::ADDI:
	case PpuOpcode::ADDIS:
	case PpuOpcode::MULLI:
	case PpuOpcode::ADDIC:
	case PpuOpcode::SUBFIC:
	case PpuOpcode::ADD:
	case PpuOpcode::SUBF:
	case PpuOpcode::NEG:
	case PpuOpcode::AND:
	case PpuOpcode::ANDC:
	case PpuOpcode::NAND:
	case PpuOpcode::OR:
	case PpuOpcode::ORC:
	case PpuOpcode::NOR:
	case PpuOpcode::XOR:
	case PpuOpcode::EQV:
	case PpuOpcode::ANDI:
	case PpuOpcode::ANDIS:
	case PpuOpcode::ORI:
	case PpuOpcode::ORIS:
	case PpuOpcode::XORI:
	case PpuOpcode::XORIS:
	case PpuOpcode::CMP:
	case PpuOpcode::CMPL:
	case PpuOpcode::CMPI:
	case PpuOpcode::CMPLI:
	case PpuOpcode::B:
	case PpuOpcode::BC:
	case PpuOpcode::MCRF:
		return true;
	default:
		return false;
	}
}

// ---------------------------------------------------------------------------
// Shared code fragments
// ---------------------------------------------------------------------------

// cr = (cr & ~(0xF << shift)) | ((v & 0xF) << shift), shift = 28 - 4*field.
// Assumes `eax` holds v in the low nibble.
void emit_cr_nibble_merge(jit::X64Emitter& e, u32 field)
{
	const u32 shift = 28 - 4 * field;
	e.load32(kScrC, jit_off::cr);              // edx = cr
	e.mov32_imm(kScrB, 0xFu << shift);         // ecx = mask
	e.not32(kScrB);                            // ecx = ~mask
	e.and32(kScrC, kScrB);                     // edx &= ~mask
	e.shl32_imm(kScrA, u8(shift));             // eax = v << shift
	e.or32(kScrC, kScrA);                      // edx |= eax
	e.store32(kScrC, jit_off::cr);
}

// Write a CR field from comparison flags for LT/GT/EQ (AL/DL/CL) plus the
// sticky XER SO bit. `lt_cc`/`gt_cc` are the 0F 9? setcc opcodes for the
// operand signedness (setl/setg vs setb/seta).
void emit_cr_from_flags(jit::X64Emitter& e, u32 field, int lt_cc, int gt_cc)
{
	e.setcc_byte(lt_cc, kScrA);                // al = lt
	e.setcc_byte(gt_cc, kScrC);                // dl = gt
	e.setcc_byte(0x94, kScrB);                 // cl = eq
	e.load32(kScrD, jit_off::xer);
	e.shr32_imm(kScrD, 31);                    // r8d = SO
	e.movzx32_8(kScrA, kScrA);                 // eax = lt
	e.shl32_imm(kScrA, 3);
	e.movzx32_8(kScrC, kScrC);                 // edx = gt
	e.shl32_imm(kScrC, 2);
	e.or32(kScrA, kScrC);                      // eax = lt<<3 | gt<<2
	e.movzx32_8(kScrB, kScrB);                 // ecx = eq
	e.shl32_imm(kScrB, 1);
	e.or32(kScrA, kScrB);                      // eax |= eq<<1
	e.or32(kScrA, kScrD);                      // eax |= SO
	emit_cr_nibble_merge(e, field);
}

// xer_set_ov(flag): OV<-bit30, and SO<-bit31 is set when OV is set.
// `reg` holds the 0/1 OV value in its low bit.
void emit_xer_set_ov(jit::X64Emitter& e, int reg)
{
	e.load32(kScrD, jit_off::xer);
	e.and32_imm(kScrD, 0xBFFFFFFF);            // clear OV, keep SO
	e.mov32(kScrC, reg);
	e.neg32(kScrC);                            // 0 or -1
	e.and32_imm(kScrC, 0xC0000000);            // OV|SO or 0
	e.or32(kScrD, kScrC);
	e.store32(kScrD, jit_off::xer);
}

// xer_set_ca(flag): CA<-bit29.
void emit_xer_set_ca(jit::X64Emitter& e, int reg)
{
	e.load32(kScrD, jit_off::xer);
	e.and32_imm(kScrD, 0xDFFFFFFF);            // clear CA
	e.mov32(kScrC, reg);
	e.neg32(kScrC);
	e.and32_imm(kScrC, 0x20000000);            // CA or 0
	e.or32(kScrD, kScrC);
	e.store32(kScrD, jit_off::xer);
}

// ---------------------------------------------------------------------------
// Trace building
// ---------------------------------------------------------------------------

struct CondExitStub
{
	u32 taken_ea = 0;
	u16 steps = 0;
	jit::X64Emitter::Patch jnz{0};
};

// Emit the body of one instruction. `cur_ea` is the instruction's address and
// `exit_steps` the number of consumed steps reported if this instruction is
// the last one executed on the current path (used by branch exits).
void emit_one(jit::X64Emitter& e, const PpuInstruction& inst, u32 cur_ea, u16 exit_steps,
              std::vector<CondExitStub>& stubs)
{
	switch (inst.op)
	{
	case PpuOpcode::ADDI:
		if (inst.ra)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
			e.add64_imm(kScrA, u32(s32(inst.simm16)));
			e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		}
		else
		{
			e.mov_imm32s(kScrA, u32(s32(inst.simm16)));
			e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		}
		break;

	case PpuOpcode::ADDIS:
	{
		const u32 imm = u32(s32(inst.simm16 << 16));
		if (inst.ra)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
			e.add64_imm(kScrA, imm);
			e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		}
		else
		{
			e.mov_imm32s(kScrA, imm);
			e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		}
		break;
	}

	case PpuOpcode::MULLI:
		e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
		e.imul64_imm32(kScrA, u32(s32(inst.simm16)));
		e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		break;

	case PpuOpcode::ADDIC:
		e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
		e.add64_imm(kScrA, u32(s32(inst.simm16))); // CF = carry
		e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		e.setcc_byte(0x92, kScrC);                 // setb dl
		e.movzx32_8(kScrC, kScrC);
		emit_xer_set_ca(e, kScrC);
		if (inst.rc0)
		{
			e.test64(kScrA);
			emit_cr_from_flags(e, 0, 0x9C, 0x9F);
		}
		break;

	case PpuOpcode::SUBFIC:
		e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
		e.not64(kScrA);                            // ~ra
		e.add64_imm(kScrA, u32(s32(inst.simm16)));
		e.setcc_byte(0x92, kScrB);                 // setb cl  (carry 1)
		e.movzx32_8(kScrB, kScrB);
		e.add64_imm(kScrA, 1);
		e.setcc_byte(0x92, kScrC);                 // setb dl  (carry 2)
		e.movzx32_8(kScrC, kScrC);
		e.or32(kScrB, kScrC);                      // carry = carry1 | carry2
		e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		emit_xer_set_ca(e, kScrB);
		break;

	case PpuOpcode::ADD:
		e.load64(kScrC, jit_off::gpr + 8 * inst.ra);
		e.load64(kScrB, jit_off::gpr + 8 * inst.rb);
		e.mov64(kScrA, kScrC);
		e.add64(kScrA, kScrB);
		e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		if (inst.oe)
		{
			e.setcc_byte(0x90, kScrA);             // seto al
			e.movzx32_8(kScrA, kScrA);
			emit_xer_set_ov(e, kScrA);
		}
		if (inst.rc0)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.rd);
			e.test64(kScrA);
			emit_cr_from_flags(e, 0, 0x9C, 0x9F);
		}
		break;

	case PpuOpcode::SUBF:
		e.load64(kScrC, jit_off::gpr + 8 * inst.ra);
		e.load64(kScrB, jit_off::gpr + 8 * inst.rb);
		e.mov64(kScrA, kScrB);
		e.sub64(kScrA, kScrC);                     // rb - ra; OF = signed overflow
		e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		if (inst.oe)
		{
			e.setcc_byte(0x90, kScrA);             // seto al
			e.movzx32_8(kScrA, kScrA);
			emit_xer_set_ov(e, kScrA);
		}
		if (inst.rc0)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.rd);
			e.test64(kScrA);
			emit_cr_from_flags(e, 0, 0x9C, 0x9F);
		}
		break;

	case PpuOpcode::NEG:
		e.load64(kScrB, jit_off::gpr + 8 * inst.ra);
		e.xor32(kScrA, kScrA);                     // eax = 0 (zeroes rax)
		e.sub64(kScrA, kScrB);                     // rax = -ra
		e.store64(kScrA, jit_off::gpr + 8 * inst.rd);
		if (inst.oe)
		{
			// ov = (ra>>63 == 1) && (rd>>63 != 1)  [interpreter formula]
			e.mov64(kScrC, kScrB);                 // rdx = ra
			e.shr64_imm(kScrC, 63);
			e.shr64_imm(kScrA, 63);                // rax = rd>>63
			e.xor32_imm(kScrA, 1);
			e.and32(kScrA, kScrC);
			emit_xer_set_ov(e, kScrA);
		}
		if (inst.rc0)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.rd);
			e.test64(kScrA);
			emit_cr_from_flags(e, 0, 0x9C, 0x9F);
		}
		break;

	case PpuOpcode::AND:
	case PpuOpcode::ANDC:
	case PpuOpcode::NAND:
	case PpuOpcode::OR:
	case PpuOpcode::ORC:
	case PpuOpcode::NOR:
	case PpuOpcode::XOR:
	case PpuOpcode::EQV:
		e.load64(kScrA, jit_off::gpr + 8 * inst.rs);
		e.load64(kScrB, jit_off::gpr + 8 * inst.rb);
		switch (inst.op)
		{
		case PpuOpcode::AND: e.and64(kScrA, kScrB); break;
		case PpuOpcode::ANDC: e.not64(kScrB); e.and64(kScrA, kScrB); break;
		case PpuOpcode::NAND: e.and64(kScrA, kScrB); e.not64(kScrA); break;
		case PpuOpcode::OR: e.or64(kScrA, kScrB); break;
		case PpuOpcode::ORC: e.not64(kScrB); e.or64(kScrA, kScrB); break;
		case PpuOpcode::NOR: e.or64(kScrA, kScrB); e.not64(kScrA); break;
		case PpuOpcode::XOR: e.xor64(kScrA, kScrB); break;
		case PpuOpcode::EQV: e.xor64(kScrA, kScrB); e.not64(kScrA); break;
		default: break;
		}
		e.store64(kScrA, jit_off::gpr + 8 * inst.ra);
		if (inst.rc0)
		{
			e.test64(kScrA);
			emit_cr_from_flags(e, 0, 0x9C, 0x9F);
		}
		break;

	case PpuOpcode::ANDI:
	case PpuOpcode::ANDIS:
		e.load64(kScrA, jit_off::gpr + 8 * inst.rs);
		e.mov_imm64(kScrB, inst.op == PpuOpcode::ANDI ? inst.uimm16 : (inst.uimm16 << 16));
		e.and64(kScrA, kScrB);
		e.store64(kScrA, jit_off::gpr + 8 * inst.ra);
		e.test64(kScrA);
		emit_cr_from_flags(e, 0, 0x9C, 0x9F);
		break;

	case PpuOpcode::ORI:
	case PpuOpcode::ORIS:
	case PpuOpcode::XORI:
	case PpuOpcode::XORIS:
	{
		const u64 imm = inst.op == PpuOpcode::ORIS || inst.op == PpuOpcode::XORIS ? (inst.uimm16 << 16)
		                                                                         : inst.uimm16;
		e.load64(kScrA, jit_off::gpr + 8 * inst.rs);
		e.mov_imm64(kScrB, imm);
		if (inst.op == PpuOpcode::XORI || inst.op == PpuOpcode::XORIS)
		{
			e.xor64(kScrA, kScrB);
		}
		else
		{
			e.or64(kScrA, kScrB);
		}
		e.store64(kScrA, jit_off::gpr + 8 * inst.ra);
		break;
	}

	case PpuOpcode::CMP:
	case PpuOpcode::CMPL:
	{
		const int lt = inst.op == PpuOpcode::CMPL ? 0x92 : 0x9C; // setb/setl
		const int gt = inst.op == PpuOpcode::CMPL ? 0x97 : 0x9F; // seta/setg
		if (inst.l10)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
			e.load64(kScrB, jit_off::gpr + 8 * inst.rb);
			e.cmp64(kScrA, kScrB);
		}
		else
		{
			e.load32(kScrA, jit_off::gpr + 8 * inst.ra);
			e.load32(kScrB, jit_off::gpr + 8 * inst.rb);
			e.cmp32(kScrA, kScrB);
		}
		emit_cr_from_flags(e, inst.crfd, lt, gt);
		break;
	}

	case PpuOpcode::CMPI:
	case PpuOpcode::CMPLI:
	{
		const bool l10 = inst.l10;
		if (l10)
		{
			e.load64(kScrA, jit_off::gpr + 8 * inst.ra);
			if (inst.op == PpuOpcode::CMPI)
			{
				e.mov_imm32s(kScrB, u32(s32(inst.simm16)));
				e.cmp64(kScrA, kScrB);
				emit_cr_from_flags(e, inst.crfd, 0x9C, 0x9F);
			}
			else
			{
				e.mov32_imm(kScrB, u32(inst.uimm16));
				e.cmp64(kScrA, kScrB);
				emit_cr_from_flags(e, inst.crfd, 0x92, 0x97);
			}
		}
		else
		{
			e.load32(kScrA, jit_off::gpr + 8 * inst.ra);
			if (inst.op == PpuOpcode::CMPI)
			{
				e.cmp32_imm(kScrA, u32(s32(inst.simm16)));
				emit_cr_from_flags(e, inst.crfd, 0x9C, 0x9F);
			}
			else
			{
				e.cmp32_imm(kScrA, u32(inst.uimm16));
				emit_cr_from_flags(e, inst.crfd, 0x92, 0x97);
			}
		}
		break;
	}

	case PpuOpcode::B:
		if (inst.lk)
		{
			e.store_imm64_sext(jit_off::lr, cur_ea + 4);
		}
		e.store_imm32(jit_off::nia, static_cast<u32>((inst.aa ? 0u : cur_ea) + static_cast<u64>(inst.li)));
		e.mov_eax_imm32(exit_steps);
		break;

	case PpuOpcode::BC:
	{
		if (inst.lk)
		{
			e.store_imm64_sext(jit_off::lr, cur_ea + 4);
		}
		const bool bo0 = (inst.bo & 0x10) != 0;
		const bool bo1 = (inst.bo & 0x08) != 0;
		const bool bo2 = (inst.bo & 0x04) != 0;
		const bool bo3 = (inst.bo & 0x02) != 0;

		if (!bo2)
		{
			e.load64(kScrA, jit_off::ctr);
			e.sub64_imm(kScrA, 1);
			e.store64(kScrA, jit_off::ctr);
		}

		// cond_ok (rcx)
		if (bo0)
		{
			e.mov32_imm(kScrB, 1);
		}
		else
		{
			e.load32(kScrA, jit_off::cr);
			e.shr32_imm(kScrA, u8(31 - inst.bi));
			e.and32_imm(kScrA, 1);            // cr_bit(bi)
			if (!bo1)
			{
				e.xor32_imm(kScrA, 1);        // branch on cr_bit == 0
			}
			e.mov32(kScrB, kScrA);
		}

		// ctr_ok (rax)
		if (bo2)
		{
			e.mov32_imm(kScrA, 1);
		}
		else
		{
			e.load64(kScrA, jit_off::ctr);
			e.test64(kScrA);
			e.setcc_byte(0x95, kScrA);        // setne al
			e.movzx32_8(kScrA, kScrA);
			if (bo3)
			{
				e.xor32_imm(kScrA, 1);        // branch when ctr == 0
			}
		}

		e.and32(kScrA, kScrB);                // take = ctr_ok && cond_ok

		const u32 taken = static_cast<u32>((inst.aa ? 0u : cur_ea) + static_cast<u64>(inst.bd));
		CondExitStub stub;
		stub.taken_ea = taken;
		stub.steps = exit_steps;
		stub.jnz = e.jnz_rel32();             // taken → stub (set later)
		stubs.push_back(stub);
		break;
	}

	case PpuOpcode::MCRF:
	{
		const u32 sshift = 28 - 4 * inst.crfs;
		const u32 dshift = 28 - 4 * inst.crfd;
		e.load32(kScrA, jit_off::cr);         // eax = cr
		e.mov32(kScrB, kScrA);                // ecx = cr
		e.shr32_imm(kScrB, u8(sshift));
		e.and32_imm(kScrB, 0xF);              // ecx = cr_field(crfs)
		e.mov32(kScrC, kScrA);                // edx = cr
		e.and32_imm(kScrC, u32(~(0xFu << dshift)));
		e.shl32_imm(kScrB, u8(dshift));       // v << dshift
		e.or32(kScrC, kScrB);
		e.store32(kScrC, jit_off::cr);
		break;
	}

	default:
		break;
	}
}

// Traces a block from `start`. On success fills `len/hash/words` and emits the
// seedes code into `e`. Returns false if the leading instruction is not
// inlinable (the caller then interpreter-steps that instruction).
bool build_block(const MemorySpace& mem, u32 start, u16& out_len, u64& out_hash, u32* out_words,
                 jit::X64Emitter& e)
{
	e = jit::X64Emitter{};   // start from a clean buffer
	u32 cur = start;
	int n = 0;
	u64 hash = kFnvBasis;
	bool last_is_b = false;
	std::vector<CondExitStub> stubs;

	e.push_r12();
	e.push_r15();
	e.mov_r12_rcx();
	e.mov_r15_rcx();

	while (n < kMaxBlock && mem.valid(cur, 4))
	{
		const u8* p = mem.cptr(cur);
		const u32 word = (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
		const PpuInstruction inst = ppu_decode(word);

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

		if (inst.op == PpuOpcode::B)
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
		// Straight-line / not-taken tail exits at `cur`.
		e.store_imm32(jit_off::nia, cur);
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
		e.store_imm32(jit_off::nia, stub.taken_ea);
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

// Recompute the block hash over the current memory image; returns 0 when any
// word changed or is no longer fetchable (stale).
u64 rehash(const MemorySpace& mem, const u32* words, u16 len, u32 start)
{
	u64 h = kFnvBasis;
	for (u16 i = 0; i < len; i++)
	{
		const u32 ea = start + 4u * i;
		if (!mem.valid(ea, 4))
		{
			return 0;
		}
		const u8* p = mem.cptr(ea);
		const u32 word = (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
		if (word != words[i])
		{
			return 0;
		}
		h = (h ^ word) * kFnvPrime;
	}
	return h;
}

SlotMeta* cache_lookup(const MemorySpace& mem, u32 ea)
{
	for (int i = 0; i < kSlots; i++)
	{
		SlotMeta& m = g_meta[i];
		if (!m.valid || m.start != ea)
		{
			continue;
		}
		if (rehash(mem, m.words, m.len, m.start) != m.hash)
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
SlotMeta* cache_build(const MemorySpace& mem, u32 ea)
{
	if (!ensure_pool())
	{
		return nullptr;
	}
	jit::X64Emitter e;
	u16 len = 0;
	u64 hash = 0;
	u32 words[kMaxBlock]{};
	if (!build_block(mem, ea, len, hash, words, e))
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

using BlockFn = u64 (*)(PpuState*);

u64 run_block(const SlotMeta& m, PpuState& state)
{
	auto fn = reinterpret_cast<BlockFn>(reinterpret_cast<void*>(m.code));
	return fn(&state);
}

} // namespace

PpuRunResult ppu_run_jit(PpuState& state, u64 max_steps)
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
		if (state.nia & 3)
		{
			state.illegal = true;
			state.memory_fault = true;
			state.illegal_pc = static_cast<u32>(state.nia);
			state.halted = true;
			result.halted = true;
			break;
		}
		const u32 ea = static_cast<u32>(state.nia);
		if (!state.mem.valid(ea, 4))
		{
			state.illegal = true;
			state.memory_fault = true;
			state.illegal_pc = ea;
			state.halted = true;
			result.halted = true;
			break;
		}

		SlotMeta* blk = cache_lookup(state.mem, ea);
		if (!blk)
		{
			blk = cache_build(state.mem, ea);
			if (!blk)
			{
				// Leading instruction not inlinable (or allocation failed):
				// fall back to the interpreter for exactly one step.
				if (ppu_step(state))
				{
					result.steps++;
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
				if (!ppu_step(state))
				{
					break;
				}
				result.steps++;
			}
			continue;
		}

		result.steps += run_block(*blk, state);
	}

	result.illegal = state.illegal;
	result.fetch_fault = state.fetch_fault;
	result.memory_fault = state.memory_fault;
	result.illegal_pc = static_cast<u32>(state.illegal_pc);
	result.illegal_word = state.illegal_word;
	return result;
}

} // namespace cellforge::ppu

#else // !_WIN32

// Non-Windows builds degrade to the interpreter (the x64 tracer is
// Windows-targeted for now).
namespace cellforge::ppu {

PpuRunResult ppu_run_jit(PpuState& state, u64 max_steps)
{
	return ppu_run(state, max_steps);
}

} // namespace cellforge::ppu

#endif