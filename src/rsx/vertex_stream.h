#pragma once

#include <optional>
#include <vector>

#include "rsx_address.h"
#include "vertex_fetch.h"
#include "vertex_unpack.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// Vertex attribute stream reader.
//
// `resolve_draw_addresses` says *where* a block of vertices lives and how big it
// is; this is the other half: it copies the block out of guest memory and runs
// every vertex through fetch and value conversion, yielding the float vec4s a
// vertex program would read. It is the vertex-side counterpart of
// `scan_index_elements`, and the first piece of the missing `DrawCall` consumer.
//
// A block is read as one contiguous span (`AddressContext::read_bytes`), so a
// block that is not fully mapped fails as a whole rather than half-decoding.
// ---------------------------------------------------------------------------

struct DecodedVertexStream
{
	u32 vertex_count = 0;
	// One decoded attribute per vertex, in draw order.
	std::vector<UnpackedAttribute> values;
};

// Reads `layout` for `vertex_count` consecutive vertices from a block that begins
// at `block_ea` in guest memory.
//
// `layout.stride` is the per-vertex stride -- the whole interleaved vertex size
// when this attribute is one lane of a packed vertex -- and `layout.base_offset`
// is applied within it, so a single vertex can carry several attributes and this
// still picks out the right lane. Returns nullopt when the span is empty, too
// large to address, not fully readable, or a vertex fails to fetch or decode.
std::optional<DecodedVertexStream> read_vertex_attribute_stream(const AddressContext& ctx, u32 block_ea, u32 vertex_count,
                                                                const VertexAttribute& layout);

} // namespace cellforge::rsx
