#include "vertex_data_state.h"

namespace cellforge::rsx {

u32 index_type_size(IndexArrayType type)
{
	switch (type)
	{
	case IndexArrayType::u16:
		return sizeof(std::uint16_t);
	case IndexArrayType::u32:
		return sizeof(std::uint32_t);
	default:
		return 0;
	}
}

bool index_dma_is_valid(u32 value)
{
	// Mirrors `check_index_array_dma`: anything outside the location bit and
	// the type bit is rejected outright.
	return (value & ~kIndexArrayDmaValidMask) == 0;
}

u32 VertexDataState::write_register(u32 reg, u32 value)
{
	if (const auto range = vertex_data_register_range(reg))
	{
		const u32 register_index = (reg - range->base_register) / 4u;
		if (const auto decoded = decode_vertex_data_register(range->method, register_index, value))
		{
			if (decoded->attribute_index < kVertexAttributeCount)
			{
				register_attributes[decoded->attribute_index].apply(*decoded);
			}
		}
		// SET_VERTEX_DATA* is a plain constant-attribute write, not a modifier
		// barrier, so it reports no change flag.
		return 0;
	}
	if (reg == kRegVertexDataBaseOffset)
	{
		base_offset = value;
		return vertex_base_changed;
	}
	if (reg == kRegVertexDataBaseIndex)
	{
		index_base = value;
		return index_base_changed;
	}
	if (reg == kRegIndexArrayAddress)
	{
		index_array_offset = value & kIndexArrayOffsetMask;
		// The reference modifier taxonomy covers the base offset, the base
		// index and the per-attribute array offsets, but not this register, so
		// no change flag is claimed for it.
		return 0;
	}
	if (reg >= kRegVertexDataArrayOffset &&
	    reg < kRegVertexDataArrayOffset + kVertexAttributeCount * 4u)
	{
		arrays[(reg - kRegVertexDataArrayOffset) / 4u].offset = value;
		return vertex_arrays_changed;
	}
	if (reg >= kRegVertexDataArrayFormat &&
	    reg < kRegVertexDataArrayFormat + kVertexAttributeCount * 4u)
	{
		// The reference binds ARRAY_FORMAT to a plain register write, with no
		// modifier barrier and therefore no change flag.
		const auto format = decode_vertex_array_format(value);
		if (format)
		{
			arrays[(reg - kRegVertexDataArrayFormat) / 4u].format = *format;
		}
		return 0;
	}
	if (reg == kRegIndexArrayDma)
	{
		// An illegal value is discarded and the register keeps its previous
		// contents, which is what rolling back to the latch achieves. The
		// reference additionally resynchronises the FIFO; that is a transport
		// concern this layer does not own, so it is only counted here.
		if (!index_dma_is_valid(value))
		{
			invalid_index_dma_++;
			return 0;
		}
		index_location = static_cast<MemoryLocation>(value & 0x1u);
		index_type = (value & 0x10u) ? IndexArrayType::u16 : IndexArrayType::u32;
		return 0;
	}
	if (reg == kRegFrequencyDividerOperation)
	{
		frequency_divider_mask = value;
		return 0;
	}
	if (reg == kRegVertexAttribInputMask)
	{
		input_mask = value;
		return 0;
	}
	return 0;
}

u32 align_down(u32 addr, u32 align)
{
	if (align == 0)
	{
		return addr;
	}
	// Equivalent to (0 - align) & addr, which is how the reference spells it.
	return (0u - align) & addr;
}

ResolvedDrawAddresses resolve_draw_addresses(const VertexDataState& state, const InterleavedLayout& layout,
                                             u32 vertex_count, u32 first_index, bool indexed,
                                             const AddressContext& ctx)
{
	ResolvedDrawAddresses out;

	for (u32 i = 0; i < layout.blocks.size(); ++i)
	{
		const InterleavedBlock& block = layout.blocks[i];

		// The block spans attribute_stride bytes per vertex.
		const u64 size = static_cast<u64>(block.attribute_stride) * vertex_count;
		// A block that is already out of range cannot be resolved; the size is
		// capped so a large vertex count cannot wrap the 32-bit argument.
		const u32 size32 = size > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(size);

		const auto ea = resolve_vertex_address(state.base_offset, block.base_offset,
		                                       static_cast<MemoryLocation>(block.memory_location), size32, ctx);
		if (ea)
		{
			out.blocks.push_back({ i, *ea, size32 });
		}
	}

	if (!indexed)
	{
		return out;
	}

	const u32 type_size = index_type_size(state.index_type);
	if (type_size == 0)
	{
		return out;
	}

	// The index buffer base is forced onto its element boundary. An unaligned
	// index array address therefore rounds *down*, which can move the buffer
	// start below where the guest asked for.
	const u32 aligned = align_down(state.index_array_offset, type_size);
	const auto ea = resolve_address(aligned, state.index_location, type_size, ctx);
	if (!ea)
	{
		return out;
	}
	out.index_array_ea = *ea;

	// The first element read is the draw's own first index, so the draw starts
	// `first_index` elements into the buffer. The index base offset register
	// takes no part in this address: it turns an index *value* into a vertex
	// position once the element has been read, so it belongs to the consumer
	// of the array rather than to where the array lives.
	// The resolved address is 32-bit, like the rest of the address API, so a
	// first index far enough out the end of the address space wraps.
	out.first_index_ea = static_cast<u32>(*ea + static_cast<u64>(first_index) * type_size);
	return out;
}

} // namespace cellforge::rsx
