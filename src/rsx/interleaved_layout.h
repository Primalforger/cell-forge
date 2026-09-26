#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "vertex_fetch.h"

namespace cellforge::rsx {

// rsx::limits::vertex_count
inline constexpr u32 kVertexAttributeCount = 16;

// ---------------------------------------------------------------------------
// Vertex array description and interleaved block assembly.
//
// A guest describes each attribute stream with two registers
// (rsx_vertex_data.h `data_array_format_info`):
//
//   SET_VERTEX_DATA_ARRAY_FORMAT + index  -> type, size, stride, frequency
//   SET_VERTEX_DATA_ARRAY_OFFSET + index  -> address, with the top bit
//                                            selecting the memory location
//
// The format register packs (rsx_decode.h `vertex_array_helper`):
//
//   bits [0,3)    type      3 bits, via to_vertex_base_type (0 -> uint8)
//   bits [4,8)    size      4 bits, component count
//   bits [8,16)   stride    8 bits
//   bits [16,32)  frequency 16 bits, transform rate
//
// The top bit of the offset register is *not* part of the address. It selects
// the memory location, and the address is the low 31 bits
// (`info.offset() & 0x7fffffff`, `memory_location = info.offset() >> 31`).
// Treating it as part of the address puts every buffer in the wrong half of
// the address space.
//
// The draw processor then decides which streams are actually interleaved
// (RSXDrawCommands.cpp). Two attributes share a block when their strides match
// exactly and their base addresses are within one stride of each other.
// Otherwise each gets its own block. A block whose first attribute declared a
// stride of zero describes a single vertex and is never merged into.
//
// Inline-array draws bypass all of this: every enabled array is concatenated
// into one block, whether or not the shader references it.
// ---------------------------------------------------------------------------

struct VertexArrayFormat
{
	VertexBaseType type = VertexBaseType::uint8;
	// Component count as written by the guest. Zero means the stream is off.
	u8 size = 0;
	u8 stride = 0;
	// Transform rate: how many vertices share this attribute value.
	u16 frequency = 0;

	bool enabled() const { return size != 0; }
};

std::optional<VertexArrayFormat> decode_vertex_array_format(u32 value);

// Inverse of the above: packs a format back into its register word. Lets a
// caller set an array format through the real ARRAY_FORMAT register instead of
// reaching into the state, and makes decode/pack round-tripping testable.
u32 pack_vertex_array_format(const VertexArrayFormat& format);

struct VertexArrayInput
{
	// Raw SET_VERTEX_DATA_ARRAY_OFFSET value, top bit included.
	u32 offset = 0;
	VertexArrayFormat format{};

	// Low 31 bits of the offset.
	u32 base_address() const { return offset & 0x7fffffffu; }
	// Top bit of the offset.
	u8 memory_location() const { return static_cast<u8>(offset >> 31); }
};

struct InterleavedLocation
{
	u8 index = 0;
	// True when the frequency divider is active for this attribute.
	bool modulo = false;
	u16 frequency = 0;
};

struct InterleavedBlock
{
	// True once a second attribute joins the block.
	bool interleaved = false;
	// Set when the first attribute declared a zero stride. Such a block holds
	// a single vertex and never absorbs another attribute.
	bool single_vertex = false;
	// Lowest base address seen, i.e. the real start of the vertex.
	u32 base_offset = 0;
	u8 memory_location = 0;
	// Bytes per vertex across all attributes in the block.
	u32 attribute_stride = 0;
	std::vector<InterleavedLocation> locations;
};

enum class AttributePlacement
{
	// Not referenced by this draw.
	none,
	// Sourced from a vertex array in memory.
	persistent,
	// Sourced from an attribute register or a transient block.
	transient,
};

struct InterleavedLayout
{
	std::vector<InterleavedBlock> blocks;
	// Attributes read from a constant register rather than memory.
	std::vector<u8> referenced_registers;
	std::array<AttributePlacement, kVertexAttributeCount> placement{};
};

// Attributes driven by the vertex array registers.
struct VertexArrayInputs
{
	std::array<VertexArrayInput, kVertexAttributeCount> arrays{};
	// Bit per attribute: which the shader actually reads.
	u32 input_mask = 0;
	// Bit per attribute: frequency-divider (modulo) operation.
	u32 frequency_divider_mask = 0;
	// True when a constant register also supplies this attribute.
	std::array<bool, kVertexAttributeCount> has_register_value{};
};

// Assembles interleaved blocks. `inlined` selects the inline-array path, where
// every enabled array is concatenated regardless of `input_mask`.
InterleavedLayout assemble_interleaved_blocks(const VertexArrayInputs& inputs, bool inlined);

} // namespace cellforge::rsx
