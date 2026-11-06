#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "interleaved_layout.h"
#include "rsx_address.h"
#include "vertex_data_registers.h"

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
//   NV4097_SET_VERTEX_DATA_ARRAY_FORMAT = 0x1740   (+ n, per attribute)
//   NV4097_SET_INDEX_ARRAY_ADDRESS     = 0x181c
//   NV4097_SET_INDEX_ARRAY_DMA         = 0x1820
//   NV4097_SET_FREQUENCY_DIVIDER_OPERATION = 0x1fc0
//   NV4097_SET_VERTEX_ATTRIB_INPUT_MASK    = 0x1ff0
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
//
// The remaining four report nothing, which is deliberate rather than an
// omission. They are not modifier barriers in the reference taxonomy, so there
// is no flag to report. ARRAY_FORMAT in particular does change the resulting
// layout, but the reference has no flag for it, so inventing one would make the
// flags mean something the hardware does not.
// ---------------------------------------------------------------------------

inline constexpr u32 kRegVertexDataArrayOffset = 0x1680u;
inline constexpr u32 kRegVertexDataBaseOffset = 0x1738u;
inline constexpr u32 kRegVertexDataBaseIndex = 0x173cu;
inline constexpr u32 kRegVertexDataArrayFormat = 0x1740u;
inline constexpr u32 kRegIndexArrayAddress = 0x181cu;
inline constexpr u32 kRegIndexArrayDma = 0x1820u;
inline constexpr u32 kRegFrequencyDividerOperation = 0x1fc0u;
inline constexpr u32 kRegVertexAttribInputMask = 0x1ff0u;

// True when `reg` is one of the three modifier registers whose write the
// reference defers to a draw range instead of applying immediately
// (`push_draw_parameter_change`). These are exactly the three that also report
// a change flag, which is not a coincidence: the flag is raised when the
// deferred change is applied.
inline bool is_modifier_register(u32 reg)
{
	return reg == kRegVertexDataBaseOffset || reg == kRegVertexDataBaseIndex ||
	       (reg >= kRegVertexDataArrayOffset &&
	        reg < kRegVertexDataArrayOffset + kVertexAttributeCount * 4u);
}

inline constexpr u32 kIndexArrayOffsetMask = 0x1FFFFFFFu; // 29 bits

// The only bits SET_INDEX_ARRAY_DMA accepts: the memory location is bit 0 and
// the element type is bit 4, so 0x11. `check_index_array_dma` masks with
// `~(CELL_GCM_LOCATION_MAIN | (CELL_GCM_DRAW_INDEX_ARRAY_TYPE_16 << 4))` and
// rejects anything that survives, which is why the 4-bit location field's upper
// bits are illegal too.
inline constexpr u32 kIndexArrayDmaValidMask = 0x11u;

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

// True when `value` is a legal SET_INDEX_ARRAY_DMA payload. The reference
// rejects the whole write on failure and rolls the register back to the latch.
bool index_dma_is_valid(u32 value);

struct VertexDataState
{
	// SET_VERTEX_DATA_BASE_OFFSET, used raw.
	u32 base_offset = 0;
	// SET_VERTEX_DATA_BASE_INDEX, used raw.
	u32 index_base = 0;
	// SET_INDEX_ARRAY_ADDRESS, bits [0,29).
	u32 index_array_offset = 0;
	// Index element width and memory location, both from SET_INDEX_ARRAY_DMA.
	IndexArrayType index_type = IndexArrayType::u32;
	MemoryLocation index_location = MemoryLocation::main;
	// SET_FREQUENCY_DIVIDER_OPERATION, whole register. One bit per attribute.
	u32 frequency_divider_mask = 0;
	// SET_VERTEX_ATTRIB_INPUT_MASK, whole register. One bit per attribute.
	// This is the shader-side "which attributes does the program read"; the
	// reference takes it from the vertex program metadata rather than from a
	// register write, so both routes are modelled.
	u32 input_mask = 0;
	std::array<VertexArrayInput, kVertexAttributeCount> arrays{};
	// SET_VERTEX_DATA* constant attribute values. These are separate from the
	// array path: the reference chooses them when the shader reads the
	// attribute but no ARRAY_FORMAT stream supplies it.
	std::array<RegisterVertexAttribute, kVertexAttributeCount> register_attributes{};

	// Applies a register write and returns the change flags it implies.
	// Returns 0 for registers this state does not own.
	u32 write_register(u32 reg, u32 value);

	// Writes to SET_INDEX_ARRAY_DMA that failed validation and were discarded.
	u32 invalid_index_dma_count() const { return invalid_index_dma_; }

private:
	u32 invalid_index_dma_ = 0;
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
	// Address of the first index element the draw consumes: the buffer base
	// plus the draw's first index, scaled by the element size. The index
	// *base offset* register does not appear here -- it converts an index
	// value into a vertex position when the element is read, not a byte
	// offset into the array.
	std::optional<u32> first_index_ea;
};

// Rounds `addr` down to a multiple of `align`. The reference writes this as
// `(0 - type_size) & address`, which forces index buffers onto their element
// boundary the way the hardware does.
u32 align_down(u32 addr, u32 align);

// Resolves every block in `layout` against `state` and `ctx`. `vertex_count` is
// the number of vertices the draw covers and sizes each block. `first_index` is
// the draw's first element (min_index), which offsets the index buffer; it is
// ignored when the draw is not indexed.
ResolvedDrawAddresses resolve_draw_addresses(const VertexDataState& state, const InterleavedLayout& layout,
                                             u32 vertex_count, u32 first_index, bool indexed,
                                             const AddressContext& ctx);

} // namespace cellforge::rsx
