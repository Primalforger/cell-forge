#pragma once

#include "../ppu_types.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace cellforge::ppu::jit {

// Minimal x64 byte emitter for the PPU block translator.
//
// Conventions used by the code generator:
//  - R12 and R15 both hold the pointer to the PpuState spill image for the
//    whole block (pushed/popped in the generated prologue/epilogue). Memory
//    operands must avoid the SIB + mod=0 + disp32 form (m)encoded so badly on
//    this host that even valid addresses fault), so:
//      * small offsets are encoded as [r12 + disp8] via SIB (mod=1);
//      * larger offsets are encoded as [r15 + disp32] WITHOUT a SIB byte
//        (mod=2, rm=7 + REX.B), which is a plain register+disp32 form.
//  - RAX/RCX/RDX/R8 are volatile scratch. The generated code never calls out,
//    so no further preservation is needed; RBX/RBP/R13/R14 are never touched.
//  - The block is a Win64 callable: entry RCX = PpuState*, return value RAX
//    holds the number of PPU instructions consumed on the path that was taken.
class X64Emitter
{
public:
	std::vector<u8> code;

	std::size_t size() const
	{
		return code.size();
	}

	u8* data()
	{
		return code.data();
	}

	// ---- raw bytes ---------------------------------------------------------

	void b(u8 v)
	{
		code.push_back(v);
	}

	void w(u16 v)
	{
		b(u8(v));
		b(u8(v >> 8));
	}

	void d(u32 v)
	{
		b(u8(v));
		b(u8(v >> 8));
		b(u8(v >> 16));
		b(u8(v >> 24));
	}

	void q(u64 v)
	{
		d(u32(v));
		d(u32(v >> 32));
	}

	void rex(bool w, bool r, bool x, bool bval)
	{
		b(u8(0x40u | (w ? 8u : 0u) | (r ? 4u : 0u) | (x ? 2u : 0u) | (bval ? 1u : 0u)));
	}

	void modrm(u8 mod, u8 reg, u8 rm)
	{
		b(u8((mod << 6) | ((reg & 7) << 3) | (rm & 7)));
	}

	// ---- [r12|r15 + disp] memory operands ---------------------------------
	//  - disp8 form: SIB, base R12 (0x24) or R15 (0x27), mod=1.
	//  - disp32 form: ALWAYS routed through R15 without a SIB byte (mod=10).
	// `reg_field` is the modrm "reg" field, `w` selects 64-bit operand size.
	// REX.B is always set (R12/R15 need it) and REX.R when reg_field >= 8.
	//
	// NOTE: the SIB + mod=0 + disp32 encoding is deliberately NOT used: this
	// machine misdecodes it (spurious 0xC0000005), while every other memory
	// form runs fine.

	void mem_modrm_r15_d32(u8 opcode, u8 reg_field, u32 disp, bool w)
	{
		rex(w, reg_field >= 8, false, true);
		b(opcode);
		modrm(2, reg_field, 7);       // mod=10, no SIB, rm=7 -> R15
		d(disp);
	}

	void mem_modrm_d8(u8 opcode, u8 reg_field, u8 disp8, bool w, bool base_r15)
	{
		rex(w, reg_field >= 8, false, true);
		b(opcode);
		modrm(1, reg_field, 4);       // mod=01, rm=100 -> SIB follows
		b(base_r15 ? 0x27 : 0x24);    // SIB base 7 (R15) or 4 (R12), no index
		b(disp8);
	}

	void mem_modrm(u8 opcode, u8 reg_field, u32 disp, bool w)
	{
		if (disp <= 0x7F)
		{
			mem_modrm_d8(opcode, reg_field, u8(disp), w, false);
		}
		else
		{
			mem_modrm_r15_d32(opcode, reg_field, disp, w);
		}
	}

	void load64(int reg, u32 disp)
	{
		mem_modrm(0x8B, u8(reg), disp, true);
	}

	void load32(int reg, u32 disp)
	{
		mem_modrm(0x8B, u8(reg), disp, false);
	}

	void store64(int reg, u32 disp)
	{
		mem_modrm(0x89, u8(reg), disp, true);
	}

	void store32(int reg, u32 disp)
	{
		mem_modrm(0x89, u8(reg), disp, false);
	}

	// mov dword ptr [r12+disp], imm32  (upper half of the 64-bit slot untouched)
	void store_imm32(u32 disp, u32 imm)
	{
		mem_modrm(0xC7, 0, disp, false);
		d(imm);
	}

	// mov qword ptr [r12+disp], sign_extend(imm32)
	void store_imm64_sext(u32 disp, u32 imm)
	{
		mem_modrm(0xC7, 0, disp, true);
		d(imm);
	}

	// ---- register moves ----------------------------------------------------

	// mov r32, imm32 (zero extends into the r64)
	void mov32_imm(int reg, u32 imm)
	{
		if (reg >= 8)
		{
			rex(false, false, false, true);
		}
		b(u8(0xB8 | (reg & 7)));
		d(imm);
	}

	// mov r64, sign_extend(imm32)
	void mov_imm32s(int reg, u32 imm)
	{
		rex(true, false, false, reg >= 8);
		b(0xC7);
		modrm(3, 0, u8(reg));
		d(imm);
	}

	// mov r64, imm64
	void mov_imm64(int reg, u64 imm)
	{
		rex(true, false, false, reg >= 8);
		b(u8(0xB8 | (reg & 7)));
		q(imm);
	}

	// mov r64, r/m64
	void mov64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x8B);
		modrm(3, u8(dst), u8(src));
	}

	// mov r32, r/m32
	void mov32(int dst, int src)
	{
		rex(false, dst >= 8, false, src >= 8);
		b(0x8B);
		modrm(3, u8(dst), u8(src));
	}

	// ---- 64-bit ALU, register,register -------------------------------------

	void add64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x03);
		modrm(3, u8(dst), u8(src));
	}

	void sub64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x2B);
		modrm(3, u8(dst), u8(src));
	}

	void and64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x23);
		modrm(3, u8(dst), u8(src));
	}

	void or64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x0B);
		modrm(3, u8(dst), u8(src));
	}

	void xor64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x33);
		modrm(3, u8(dst), u8(src));
	}

	void not64(int r)
	{
		rex(true, false, false, r >= 8);
		b(0xF7);
		modrm(3, 2, u8(r));
	}

	// ---- 64-bit ALU, register,imm32 ----------------------------------------

	void add64_imm(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x81);
		modrm(3, 0, u8(dst));
		d(imm);
	}

	void sub64_imm(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x81);
		modrm(3, 5, u8(dst));
		d(imm);
	}

	void and64_imm(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x81);
		modrm(3, 4, u8(dst));
		d(imm);
	}

	void or64_imm(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x81);
		modrm(3, 1, u8(dst));
		d(imm);
	}

	void xor64_imm(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x81);
		modrm(3, 6, u8(dst));
		d(imm);
	}

	// ---- 32-bit ALU, register,register -------------------------------------

	void add32(int dst, int src)
	{
		rex(false, dst >= 8, false, src >= 8);
		b(0x03);
		modrm(3, u8(dst), u8(src));
	}

	void and32(int dst, int src)
	{
		rex(false, dst >= 8, false, src >= 8);
		b(0x23);
		modrm(3, u8(dst), u8(src));
	}

	// OR r32, r/m32 (opcode 09: modrm reg field = source)
	void or32(int dst, int src)
	{
		rex(false, src >= 8, false, dst >= 8);
		b(0x09);
		modrm(3, u8(src), u8(dst));
	}

	void xor32(int dst, int src)
	{
		rex(false, dst >= 8, false, src >= 8);
		b(0x33);
		modrm(3, u8(dst), u8(src));
	}

	void sub32(int dst, int src)
	{
		rex(false, dst >= 8, false, src >= 8);
		b(0x2B);
		modrm(3, u8(dst), u8(src));
	}

	void not32(int r)
	{
		rex(false, false, false, r >= 8);
		b(0xF7);
		modrm(3, 2, u8(r));
	}

	void neg32(int r)
	{
		rex(false, false, false, r >= 8);
		b(0xF7);
		modrm(3, 3, u8(r));
	}

	// ---- 32-bit ALU, register,imm32 ----------------------------------------

	void and32_imm(int dst, u32 imm)
	{
		rex(false, false, false, dst >= 8);
		b(0x81);
		modrm(3, 4, u8(dst));
		d(imm);
	}

	void or32_imm(int dst, u32 imm)
	{
		rex(false, false, false, dst >= 8);
		b(0x81);
		modrm(3, 1, u8(dst));
		d(imm);
	}

	void xor32_imm(int dst, u32 imm)
	{
		rex(false, false, false, dst >= 8);
		b(0x81);
		modrm(3, 6, u8(dst));
		d(imm);
	}

	void add32_imm(int dst, u32 imm)
	{
		rex(false, false, false, dst >= 8);
		b(0x81);
		modrm(3, 0, u8(dst));
		d(imm);
	}

	void sub32_imm(int dst, u32 imm)
	{
		rex(false, false, false, dst >= 8);
		b(0x81);
		modrm(3, 5, u8(dst));
		d(imm);
	}

	// ---- compares / test ----------------------------------------------------

	void cmp32_imm(int dst, u32 imm)
	{
		rex(false, false, false, dst >= 8);
		b(0x81);
		modrm(3, 7, u8(dst));
		d(imm);
	}

	void cmp64_imm(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x81);
		modrm(3, 7, u8(dst));
		d(imm);
	}

	// dst <-> src arbitrary (same flags as cmp r, r/m)
	void cmp64(int a, int bs)
	{
		rex(true, a >= 8, false, bs >= 8);
		b(0x3B);
		modrm(3, u8(a), u8(bs));
	}

	void cmp32(int a, int bs)
	{
		rex(false, a >= 8, false, bs >= 8);
		b(0x3B);
		modrm(3, u8(a), u8(bs));
	}

	void test64(int r)
	{
		rex(true, r >= 8, false, r >= 8);
		b(0x85);
		modrm(3, u8(r), u8(r));
	}

	void test32(int r)
	{
		rex(false, r >= 8, false, r >= 8);
		b(0x85);
		modrm(3, u8(r), u8(r));
	}

	// ---- multiply -----------------------------------------------------------

	void imul64(int dst, int src)
	{
		rex(true, dst >= 8, false, src >= 8);
		b(0x0F);
		b(0xAF);
		modrm(3, u8(dst), u8(src));
	}

	void imul64_imm32(int dst, u32 imm)
	{
		rex(true, false, false, dst >= 8);
		b(0x69);
		modrm(3, u8(dst), u8(dst));
		d(imm);
	}

	// ---- shifts --------------------------------------------------------------

	void shl32_imm(int r, u8 imm)
	{
		rex(false, false, false, r >= 8);
		b(0xC1);
		modrm(3, 4, u8(r));
		b(imm);
	}

	void shl64_imm(int r, u8 imm)
	{
		rex(true, false, false, r >= 8);
		b(0xC1);
		modrm(3, 4, u8(r));
		b(imm);
	}

	void shr32_imm(int r, u8 imm)
	{
		rex(false, false, false, r >= 8);
		b(0xC1);
		modrm(3, 5, u8(r));
		b(imm);
	}

	void shr64_imm(int r, u8 imm)
	{
		rex(true, false, false, r >= 8);
		b(0xC1);
		modrm(3, 5, u8(r));
		b(imm);
	}

	// ---- setcc / movzx ------------------------------------------------------

	// `cc` is the 0F 9? opcode (sete=0x94, setne=0x95, setb=0x92, seta=0x97,
	// setl=0x9C, setg=0x9F, seto=0x90...). Writes the low byte of `byte_reg`.
	void setcc_byte(int cc, int byte_reg)
	{
		if (byte_reg >= 8)
		{
			rex(false, false, false, true); // r8b..r15b
		}
		b(0x0F);
		b(u8(cc));
		modrm(3, 0, u8(byte_reg));
	}

	void movzx32_8(int dst, int src_byte)
	{
		rex(false, dst >= 8, false, src_byte >= 8);
		b(0x0F);
		b(0xB6);
		modrm(3, u8(dst), u8(src_byte));
	}

	// ---- 8-bit memory access -----------------------------------------------

	void load8(int reg, u32 disp)
	{
		mem_modrm(0x8A, u8(reg), disp, false);
	}

	// movzx r32, byte ptr [r15+disp32]  (zero-extends the byte; no SIB).
	void load8zx(int reg, u32 disp)
	{
		rex(false, reg >= 8, false, true);
		b(0x0F);
		b(0xB6);
		modrm(2, u8(reg), 7);
		d(disp);
	}

	void store8(int reg, u32 disp)
	{
		mem_modrm(0x88, u8(reg), disp, false);
	}

	// ---- byte swap (32-bit) --------------------------------------------------

	// bswap r32: 0F C8+r, REX.B for r8..r15.
	void bswap32(int reg)
	{
		rex(false, false, false, reg >= 8);
		b(0x0F);
		b(u8(0xC8 | (reg & 7)));
	}

	// ---- [r12 + index] memory operands --------------------------------------
	// mod=00 + SIB (base R12 via REX.B, index `idx`, scale 1, no disp). This is
	// the disp-less form, so it avoids the broken SIB+mod=00+disp32 encoding.

	void mem_modrm_indexed(u8 opcode, u8 reg_field, int idx, bool w)
	{
		rex(w, reg_field >= 8, idx >= 8, true);
		b(opcode);
		modrm(0, reg_field, 4);      // mod=00, rm=100 -> SIB follows
		b(u8(((idx & 7) << 3) | 4));            // scale=0 (x1), index, base=R12
	}

	// Like mem_modrm_indexed, but with a signed disp8 (mod=01) folded in, so the
	// effective address is [r12 + index + disp8].
	void mem_modrm_indexed_disp8(u8 opcode, u8 reg_field, int idx, bool w, s8 disp)
	{
		rex(w, reg_field >= 8, idx >= 8, true);
		b(opcode);
		modrm(1, reg_field, 4);      // mod=01, rm=100 -> SIB + disp8 follows
		b(u8(((idx & 7) << 3) | 4)); // scale=0 (x1), index, base=R12
		b(u8(disp));
	}

	void load32_indexed(int reg, int idx)
	{
		mem_modrm_indexed(0x8B, u8(reg), idx, false);
	}

	void store32_indexed(int reg, int idx)
	{
		mem_modrm_indexed(0x89, u8(reg), idx, false);
	}

	void load32_indexed_disp8(int reg, int idx, s8 disp)
	{
		mem_modrm_indexed_disp8(0x8B, u8(reg), idx, false, disp);
	}

	void store32_indexed_disp8(int reg, int idx, s8 disp)
	{
		mem_modrm_indexed_disp8(0x89, u8(reg), idx, false, disp);
	}

	// ---- jumps (rel32, patched later) --------------------------------------

	struct Patch
	{
		std::size_t at;
	};

	Patch jmp_rel32()
	{
		b(0xE9);
		d(0);
		return Patch{code.size() - 4};
	}

	Patch jnz_rel32()
	{
		b(0x0F);
		b(0x85);
		d(0);
		return Patch{code.size() - 4};
	}

	Patch jz_rel32()
	{
		b(0x0F);
		b(0x84);
		d(0);
		return Patch{code.size() - 4};
	}

	void patch_rel32(Patch p, std::size_t target)
	{
		const auto rel = static_cast<s64>(target) - static_cast<s64>(p.at + 4);
		const u32 r = static_cast<u32>(rel);
		code[p.at] = u8(r);
		code[p.at + 1] = u8(r >> 8);
		code[p.at + 2] = u8(r >> 16);
		code[p.at + 3] = u8(r >> 24);
	}

	// ---- prologue / epilogue ------------------------------------------------

	void push_r12()
	{
		rex(false, false, false, true);
		b(0x54);
	}

	void pop_r12()
	{
		rex(false, false, false, true);
		b(0x5C);
	}

void mov_r12_rcx()
{
	b(0x49);             // REX.W + REX.B
	b(0x89);             // MOV r/m64, r64 (dest = r/m field)
	modrm(3, 1, 4);      // 0xCC: dst rm=4 -> R12, src reg=1 -> RCX
}

	void mop_r15_push_pop(bool popv)
	{
		rex(false, false, false, true);
		b(popv ? 0x5F : 0x57);
	}

	void push_r15()
	{
		mop_r15_push_pop(false);
	}

	void pop_r15()
	{
		mop_r15_push_pop(true);
	}

	void mov_r15_rcx()
	{
		rex(true, false, false, true);
		b(0x89);
		modrm(3, 1, 7);
	}

	void mov_eax_imm32(u32 v)
	{
		b(0xB8);
		d(v);
	}

	void ret()
	{
		b(0xC3);
	}
};

} // namespace cellforge::ppu::jit