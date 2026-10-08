#include "spu_ir_xlat.h"

namespace cellforge::spu::ir {

Function translate(const DecodedInst&, u32 pc)
{
  (void)pc;
  Function f;
  Block b;
  b.start_pc = 0;
  Inst i;
  i.op = Op::Nop;
  i.pc = 0;
  b.insts.push_back(i);
  f.blocks.push_back(std::move(b));
  return f;
}

} // namespace cellforge::spu::ir