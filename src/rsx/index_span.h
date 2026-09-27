#pragma once

#include <cstddef>
#include <optional>
#include <span>

#include "rsx_address.h"
#include "vertex_data_state.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// Consuming an index buffer (RPCS3 `Emu/RSX/Common/BufferUtils.cpp`,
// `Emu/RSX/VK/VKVertexBuffers.cpp`).
//
// `resolve_draw_addresses` produces the address of the first index element and
// leaves everything about the *contents* of the array to whoever reads it. That
// split matches the reference, where `get_raw_index_array` hands back a byte
// span and the renderer works from the span outwards.
//
// The scan below is the part of that path with no GPU behind it: it finds which
// vertices a draw actually touches, which is what a renderer needs before it
// can size a vertex upload. It reads the index elements big-endian, exactly as
// the guest wrote them.
// ---------------------------------------------------------------------------

// What walking a draw's index elements found.
struct IndexScan
{
	// Elements actually examined. A span shorter than the draw asked for stops
	// the scan early rather than reading past the end.
	u32 element_count = 0;
	// Smallest and largest raw value seen. Primitive restart markers are not
	// vertices, so they take no part in either bound.
	u32 min_index = 0;
	u32 max_index = 0;
	// False when every element was a restart marker, or the span was empty. Such
	// a draw has no vertices to fetch.
	bool has_vertex = false;
	// True when at least one element matched the restart index.
	bool uses_restart = false;
};

// Walks `count` index elements out of `indices`. `restart_index` is only
// consulted when `restart_enabled`, which is what distinguishes a strip from a
// fan.
IndexScan scan_index_elements(std::span<const std::byte> indices, IndexArrayType type, u32 count,
                              bool restart_enabled, u32 restart_index);

// Reads `count` index elements from guest memory starting at `first_ea`, which
// is the `ResolvedRange::first_index_ea` an address resolution already produced.
// Elements are fetched one at a time so a range that crosses into an unmapped
// page stops where the data runs out rather than failing outright.
//
// Absent a `ctx.read_bytes` there is no memory to read and the scan is empty;
// use the span overload when the elements are already in hand.
IndexScan scan_index_elements(const AddressContext& ctx, u32 first_ea, IndexArrayType type, u32 count,
                              bool restart_enabled, u32 restart_index);

// The range a renderer must supply to the draw call.
struct RebasedIndexRange
{
	// Where the first needed vertex sits, after the index base offset is folded
	// in. The GPU wants the smallest value it can be given.
	u32 vertex_base = 0;
	// Number of consecutive vertices the draw spans.
	u32 vertex_count = 0;
	// The unmodified minimum. Kept because the draw call addresses vertices as
	// `vertex_base + index`, so a rebased base has to be compensated by the
	// original minimum.
	u32 index_base = 0;
	// False when the scan found no vertices, so there is nothing to draw.
	bool valid = false;
};

// RPCS3 `VKGSRender::upload_vertex_data`: the span is `max - min + 1` wide, and
// only a rebase moves the base the GPU is told about. `index_base_offset` is
// the value of `kRegVertexDataBaseIndex`; `rebase` is the draw's rebase flag.
RebasedIndexRange rebase_index_scan(const IndexScan& scan, u32 index_base_offset, bool rebase);

// The bytes of vertex data a range needs, measured from the block base.
struct VertexDataWindow
{
	// Byte offset of the first vertex, i.e. `vertex_base * attribute_stride`.
	u32 first = 0;
	// Total bytes spanned by the range.
	u32 size = 0;
	bool valid = false;
};

// The slice of a block a range covers. Absent when the range is invalid, the
// stride is zero, or the span runs past the 32-bit address space -- a stride of
// zero means the block holds a constant attribute and has no per-vertex bytes
// to window at all.
std::optional<VertexDataWindow> vertex_data_window(const RebasedIndexRange& range, u32 attribute_stride);

} // namespace cellforge::rsx
