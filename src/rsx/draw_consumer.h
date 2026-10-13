#pragma once

#include <vector>

#include "draw_pipeline.h"
#include "index_span.h"
#include "primitive_assembler.h"
#include "vertex_data_state.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// Draw consumer glue.
//
// The pieces of a draw consumer all exist -- address resolution
// (`draw_pipeline`), the index scan (`index_span`), value decoding
// (`vertex_stream`) and topology assembly (`primitive_assembler`) -- but the scan
// deliberately reports only bounds and never the elements themselves, so nothing
// feeds a resolved range into the assembler. These functions are that seam: the
// ordered index values of a range, and the native index list they assemble into.
//
// Vertex decoding is left to `read_vertex_attribute_stream`; a caller pairs the
// one with the other using the resolved block it already has.
// ---------------------------------------------------------------------------

// Reads a range's index values in order: from memory at `range.first_index_ea`
// when the draw is indexed, or the sequential 0..count-1 range when it is not
// (the reference's `iota`). Reading stops at the first element that is not fully
// mapped, so a range running off the end yields exactly the values that were
// readable. Elements are big-endian, as the guest wrote them.
std::vector<u32> read_range_indices(const AddressContext& ctx, const ResolvedRange& range, IndexArrayType type);

// The native index list for a resolved range, ready to walk: the range's values
// (as read by `read_range_indices`) assembled into native primitives for
// `primitive`, honouring primitive restart.
AssembledPrimitives consume_draw_range(const AddressContext& ctx, const ResolvedRange& range, IndexArrayType type,
                                       PrimitiveType primitive, bool restart_enabled, u32 restart_index);

} // namespace cellforge::rsx
