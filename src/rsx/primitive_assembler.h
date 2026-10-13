#pragma once

#include <cstdint>
#include <vector>

#include "draw_call.h"
#include "vertex_data_state.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// Primitive assembly.
//
// The hardware rasterises only a handful of "native" topologies (points, lines,
// line strips, triangles, triangle strips, quad strips); the rest -- line loops,
// polygons, triangle fans and quads -- are expanded on the CPU into native
// primitives first. This is the reference's index-buffer upload path
// (`Emu/RSX/Common/BufferUtils.cpp`): `is_primitive_native` decides which types
// are drawn as-is, `get_index_count` sizes the expansion, and
// `write_index_array_data_to_buffer` performs it (with the fan, quads and
// line-loop expanders). Primitive restart is honoured throughout, and a restart
// marker that has to survive -- because a strip depends on it -- is normalised to
// the index type's maximum value, exactly as the reference does.
//
// This closes the vertex side of the `DrawCall` consumer: the caller converts a
// draw's index values (or the sequential 0..n-1 range of a non-indexed draw) into
// native index lists a rasteriser can walk.
// ---------------------------------------------------------------------------

// Reference `BufferUtils.cpp:is_primitive_native`.
bool is_primitive_native(PrimitiveType type);

// Reference `BufferUtils.cpp:get_index_count`: number of indices a draw of
// `initial_index_count` indices expands to. Equal to the input for native types.
u32 primitive_index_count(PrimitiveType type, u32 initial_index_count);

struct AssembledPrimitives
{
	// Flat list of native-primitive indices. A surviving restart marker is the
	// index type's maximum value (0xFFFF or 0xFFFFFFFF), so a strip consumer
	// breaks there.
	std::vector<u32> indices;
	// Bounds over the real (non-restart) indices. With no indices, `min_index`
	// stays at the index limit and `max_index` at 0, as in the reference.
	u32 min_index = 0;
	u32 max_index = 0;
};

// Reference `BufferUtils.cpp:write_index_array_data_to_buffer`. Expands `src` (a
// draw's index values, or the sequential 0..n-1 range of a non-indexed draw) into
// native primitives for `type`, honouring primitive restart.
//
// `index_type` selects the restart sentinel (0xFFFF for 16-bit indices, else
// 0xFFFFFFFF) and, for 16-bit indices, disables restart when `restart_index`
// cannot be represented. `restart_enabled` off passes indices through unchanged.
AssembledPrimitives assemble_primitives(PrimitiveType type, const std::vector<u32>& src, IndexArrayType index_type,
                                        bool restart_enabled, u32 restart_index);

} // namespace cellforge::rsx
