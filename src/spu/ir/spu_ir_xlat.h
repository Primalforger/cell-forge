#pragma once

#include "spu_ir.h"
#include "../decoder.h"

namespace cellforge::spu::ir {

Function translate(const DecodedInst& dec, u32 pc);

} // namespace cellforge::spu::ir