#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "interleaved_layout.h"
#include "rsx_address.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// Vertex data registers and end-to-end address resolution.
//
// This ties the previous slices together: it holds the guest's vertex data
// registers, reports which of them changed so a draw can be invalidated, and
// turns an assembled draw into real addresses.
//
// Register numbers, as byte offsets (the reference enum divides by 4, so these
// are the pre-shift values):
//
//   NV4097_SET_VERTEX_DATA_ARRAY_OFFSET = 0x1680   (+ n, per attribute)
//   NV4097_SET_VERTEX_DATA_BASE_OFFSET  = 0x1738
//   NV4097_SET_VERTEX_DATA_BASE_INDEX   = 0x173c
//   NV4097_SET_INDEX_ARRAY_ADDRESS     = 0x181c
//
// Note 0x181c sits between SET_TRANSFORM_PROGRAM (0x1818) and
// SET_DRAW_INDEX_ARRAY (0x1824), inside the range the command processor
// already decodes, so it has to be recognised rather than skipped.
//
// The base offset and base index registers decode to the raw value with no bit
// manipulation; the index array address is bits [0,29).
//
// A write to any of these invalidates a draw in a specific way, and the
// taxonomy matters because it decides how much of a cached draw survives
// (NV47/FW/draw_call.cpp):
//
//   SET_VERTEX_DATA_BASE_OFFSET  -> vertex_base_changed
//   SET_VERTEX_DATA_ARRAY_OFFSET -> vertex_arrays_changed
//   SET_VERTEX_DATA_BASE_INDEX   -> index_base_changed
// ---------------------------------------------------------------------------

inline constexpr u32 kRegVertexDataArrayOffset = 0x1680u;
inline constexpr u32 kRegVertexDataBaseOffset = 0x1738u;
inline constexpr u32 kRegVertexDataBaseIndex = 0x173cu;
inline constexpr u32 kRegIndexArrayAddress = 0x181cu;

inline constexpr u32 kIndexArrayOffsetMask = 0x1FFFFFFFu; // 29 bits

// Which parts of a cached draw a register write invalidates.
enum VertexDataChange : u32
{
	vertex_base_changed = 1u << 0,
	vertex_arrays_changed = 1u << 1,
	index_base_changed = 1u << 2,
};

enum class IndexArrayType : u8
{
	u16,
	u32,
};

u32 index_type_size(IndexArrayType type);

struct VertexDataState
{
	// SET_VERTEX_DATA_BASE_OFFSET, used raw.
	u32 base_offset = 0;
	// SET_VERTEX_DATA_BASE_INDEX, used raw.
	u32 index_base = 0;
	// SET_INDEX_ARRAY_ADDRESS, bits [0,29).
	u32 index_array_offset = 0;
	// Index element width. The reference decoder for the index array address
	// register exposes only the 29-bit offset, so the type is tracked here
	// rather than decoded from bits that were not verified.
	IndexArrayType index_type = IndexArrayType::u32;
	std::array<VertexArrayInput, kVertexAttributeCount> arrays{};

	// Applies a register write and returns the change flags it implies.
	// Returns 0 for registers this state does not own.
	u32 write_register(u32 reg, u32 value);
};

struct ResolvedBlock
{
	// Index into the layout's block list.
	u32 block_index = 0;
	// Real address of the block's first vertex.
	u32 ea = 0;
	// Bytes spanned by the block, i.e. attribute_stride * vertex count.
	u32 size = 0;
};

struct ResolvedDrawAddresses
{
	std::vector<ResolvedBlock> blocks;
	// Base of the index buffer, already rounded down to the index element
	// size. Absent when the draw is not indexed or the address is unmapped.
	std::optional<u32> index_array_ea;
	// Address of the first index element, i.e. base plus the first index
	// scaled by the element size.
	std::optional<u32> first_index_ea;
};

// Rounds `addr` down to a multiple of `align`. The reference writes this as
// `(0 - type_size) & address`, which forces index buffers onto their element
// boundary the way the hardware does.
u32 align_down(u32 addr, u32 align);

// Resolves every block in `layout` against `state` and `ctx`. `vertex_count` is
// the number of vertices the draw covers and sizes each block.
ResolvedDrawAddresses resolve_draw_addresses(const VertexDataState& state, const InterleavedLayout& layout,
                                             u32 vertex_count, bool indexed, const AddressContext& ctx);

} // namespace cellforge::rsx
