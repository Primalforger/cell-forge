#include "interleaved_layout.h"

namespace cellforge::rsx {

std::optional<VertexArrayFormat> decode_vertex_array_format(u32 value)
{
	VertexArrayFormat out;

	// type_raw is 3 bits, but to_vertex_base_type maps a raw 0 to the default
	// uint8 rather than to "undefined".
	const u32 type_raw = value & 0x7u;
	const auto type = to_vertex_base_type(type_raw);
	if (!type)
	{
		return std::nullopt;
	}
	out.type = *type;

	// A size above 4 is not a component count the hardware can express. Note
	// that the field is 4 bits wide, so 5..15 are encodable but meaningless.
	const u32 size = (value >> 4) & 0xfu;
	if (size > 4)
	{
		return std::nullopt;
	}
	out.size = static_cast<u8>(size);

	out.stride = static_cast<u8>((value >> 8) & 0xffu);
	out.frequency = static_cast<u16>((value >> 16) & 0xffffu);
	return out;
}

u32 pack_vertex_array_format(const VertexArrayFormat& format)
{
	// Mirrors the field layout decode reads: type [0,4), size [4,8),
	// stride [8,16), frequency [16,32).
	return (static_cast<u32>(format.type) & 0x7u) | ((static_cast<u32>(format.size) & 0xfu) << 4) |
	       ((static_cast<u32>(format.stride) & 0xffu) << 8) | ((static_cast<u32>(format.frequency) & 0xffffu) << 16);
}
InterleavedLayout assemble_interleaved_blocks(const VertexArrayInputs& inputs, bool inlined)
{
	InterleavedLayout layout;
	layout.placement.fill(AttributePlacement::none);

	// ---- inline-array path -------------------------------------------------
	// Every enabled array is concatenated into a single block, whether or not
	// the shader references it: the reference notes the stride must be updated
	// even for a disabled stream, because the vertices are laid out as one
	// packed run.
	if (inlined)
	{
		InterleavedBlock block;
		block.interleaved = true;

		for (u32 index = 0; index < kVertexAttributeCount; ++index)
		{
			const VertexArrayInput& arr = inputs.arrays[index];
			if (!arr.format.enabled())
			{
				continue;
			}

			const auto size = vertex_type_size(arr.format.type, arr.format.size);
			if (!size)
			{
				continue;
			}

			block.attribute_stride += *size;
			block.locations.push_back({ static_cast<u8>(index), false, 1 });

			if (inputs.input_mask & (1u << index))
			{
				layout.placement[index] = AttributePlacement::transient;
			}
		}

		// An inline array with no enabled streams produces no block.
		if (block.attribute_stride != 0)
		{
			layout.blocks.push_back(std::move(block));
		}
		return layout;
	}

	// ---- array path --------------------------------------------------------
	for (u32 index = 0; index < kVertexAttributeCount; ++index)
	{
		if (!(inputs.input_mask & (1u << index)))
		{
			// Unreferenced; leave placement as none.
			continue;
		}

		const VertexArrayInput& arr = inputs.arrays[index];

		if (!arr.format.enabled())
		{
			// No array feed, so the value has to come from a register.
			if (inputs.has_register_value[index])
			{
				layout.referenced_registers.push_back(static_cast<u8>(index));
				layout.placement[index] = AttributePlacement::transient;
			}
			continue;
		}

		layout.placement[index] = AttributePlacement::persistent;

		const u32 base_address = arr.base_address();
		const u32 stride = arr.format.stride;
		const bool modulo = (inputs.frequency_divider_mask & (1u << index)) != 0;

		bool merged = false;
		for (InterleavedBlock& block : layout.blocks)
		{
			// A single-vertex block holds exactly one attribute by definition.
			if (block.single_vertex)
			{
				continue;
			}

			// Strides must agree exactly for the streams to be interleaved.
			if (block.attribute_stride != stride)
			{
				continue;
			}

			// The two bases must sit within one stride of each other.
			if (base_address > block.base_offset)
			{
				if (base_address - block.base_offset > stride)
				{
					continue;
				}
			}
			else
			{
				if (block.base_offset - base_address > stride)
				{
					continue;
				}
				// Matching, and lower than the block's current base: the vertex
				// actually starts here.
				block.base_offset = base_address;
			}

			block.locations.push_back({ static_cast<u8>(index), modulo, arr.format.frequency });
			block.interleaved = true;
			merged = true;
			break;
		}

		if (merged)
		{
			continue;
		}

		InterleavedBlock block;
		block.base_offset = base_address;
		block.attribute_stride = stride;
		block.memory_location = arr.memory_location();
		block.locations.push_back({ static_cast<u8>(index), modulo, arr.format.frequency });

		if (block.attribute_stride == 0)
		{
			// A zero stride means one tightly packed vertex, not an array. The
			// real size comes from the attribute's own type and component count.
			block.single_vertex = true;
			if (const auto size = vertex_type_size(arr.format.type, arr.format.size))
			{
				block.attribute_stride = *size;
			}
		}

		layout.blocks.push_back(std::move(block));
	}

	return layout;
}

} // namespace cellforge::rsx
