#pragma once

#include "../spu_types.h"

#include <array>
#include <cstddef>
#include <vector>

namespace cellforge::spu::ir {

enum class Op
{
  Nop,
  Lqd,
  Stqd,
  Lqx,
  Stqx,
  Lqa,
  Stqa,
  Lqr,
  Stqr,
  Ldl,
  Stl,
  Lsl,
  Stsl,
  A,
  Sfh,
  And,
  Or,
  Xor,
  Nand,
  Nor,
  Eqv,
  Sfx,
  Bisl,
  Cgt,
  Clgt,
  Ceq,
  Br,
  Bra,
  Brsl,
  Brasl,
  Brnz,
  Brz,
  Brhnz,
  Brhz,
  Iret,
  Bisled,
  Rdch,
  Wrch,
  Put,
  Get,
  Putlluc,
  Putllc,
  Getllar,
  Putlist,
  Getlist,
  Sndsig,
};

enum class OperandKind
{
  None,
  Imm7,
  Imm10,
  Imm16,
  Imm18,
  Reg,
  RegPair,
};

struct Operand
{
  OperandKind kind = OperandKind::None;
  u32 value = 0;
};

struct Inst
{
  Op op = Op::Nop;
  Operand dst{};
  Operand src0{};
  Operand src1{};
  u32 pc = 0;
};

struct Block
{
  u32 start_pc = 0;
  std::vector<Inst> insts;
};

struct Function
{
  std::vector<Block> blocks;
};

} // namespace cellforge::spu::ir