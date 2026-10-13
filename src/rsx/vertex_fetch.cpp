#include "vertex_fetch.h"

namespace cellforge::rsx {

std::optional<VertexBaseType> to_vertex_base_type(u32 raw)
{
	// A raw 0 is not the "undefined" type: gcm_enums.h maps it to the default,
	// which is uint8.
	if (raw == 0)
	{
		return VertexBaseType::uint8;
	}
	if (raw > 7)
	{
		return std::nullopt;
	}
	return static_cast<VertexBaseType>(raw);
}

namespace {

// Bytes per single component.
u32 component_size(VertexBaseType type)
{
	switch (type)
	{
	case VertexBaseType::snorm16:
	case VertexBaseType::sint16:
		return sizeof(u16);
	case VertexBaseType::float32:
		return sizeof(float);
	case VertexBaseType::float16:
		return 2;
	case VertexBaseType::unorm8:
	case VertexBaseType::uint8:
		// ub256 is four independent bytes packed into one word; unorm8 likewise
		// reads one byte per component.
		return sizeof(u8);
	case VertexBaseType::cmp32:
		// cmp is a single packed 32-bit word rather than N components.
		return 4;
	default:
		return 0;
	}
}

} // namespace

u32 stored_component_count(VertexBaseType type, u32 size)
{
	// Every type but 32-bit float stores a 3-component attribute padded out to
	// four, so the RGB actually occupies an RGBA slot.
	if (size == 3 && type != VertexBaseType::float32)
	{
		return 4;
	}
	return size;
}

std::optional<u32> vertex_type_size(VertexBaseType type, u32 size)
{
	if (size < 1 || size > 4)
	{
		return std::nullopt;
	}

	if (type == VertexBaseType::cmp32)
	{
		// Always one packed word, whatever the component count claims.
		return 4;
	}
	if (type == VertexBaseType::uint8)
	{
		// ub256 is only meaningful as a full 4-component attribute.
		if (size != 4)
		{
			return std::nullopt;
		}
		return 4;
	}

	const u32 comp = component_size(type);
	if (comp == 0)
	{
		return std::nullopt;
	}

	const u32 stored = stored_component_count(type, size);
	return comp * stored;
}

std::optional<FetchedAttribute> fetch_vertex_attribute(const VertexAttribute& attr, u32 vertex_index)
{
	const auto size_opt = vertex_type_size(attr.type, attr.size);
	if (!size_opt)
	{
		return std::nullopt;
	}
	const u32 bytes = *size_opt;

	FetchedAttribute out;
	out.count = stored_component_count(attr.type, attr.size);
	out.byte_size = bytes;

	if (attr.source == AttributeSource::constant_register)
	{
		// Constant attributes live in the register, not memory. A 3-component
		// constant is still stored as four words, the last being padding.
		out.offset = 0;
		const u32 stored = out.count;
		for (u32 i = 0; i < 4; ++i)
		{
			out.raw[i] = i < stored ? attr.constant[i] : 0u;
		}
		return out;
	}

	if (attr.data == nullptr)
	{
		return std::nullopt;
	}

	// 64-bit arithmetic: vertex_index * stride can exceed 32 bits for a large
	// index against a large stride.
	const u64 offset = static_cast<u64>(attr.base_offset) + static_cast<u64>(vertex_index) * attr.stride;
	const u64 end = offset + bytes;
	if (end > static_cast<u64>(attr.data_size))
	{
		return std::nullopt;
	}

	out.offset = static_cast<u32>(offset);
	const u8* p = attr.data + offset;

	// Component width in bytes, and whether it is byte-swapped on the way out.
	u32 comp_bytes = component_size(attr.type);
	const bool swap = attr.big_endian && comp_bytes > 1;

	// cmp32 is a single packed word rather than N independent components.
	if (attr.type == VertexBaseType::cmp32)
	{
		u32 word = 0;
		for (u32 i = 0; i < 4; ++i)
		{
			word = (word << 8) | p[i];
		}
		out.raw[0] = word;
		return out;
	}

	for (u32 i = 0; i < out.count; ++i)
	{
		const u8* c = p + i * comp_bytes;
		u32 value = 0;
		if (swap)
		{
			for (u32 b = 0; b < comp_bytes; ++b)
			{
				value = (value << 8) | c[b];
			}
		}
		else
		{
			for (u32 b = 0; b < comp_bytes; ++b)
			{
				value |= static_cast<u32>(c[b]) << (8 * b);
			}
		}
		out.raw[i] = value;
	}

	return out;
}

} // namespace cellforge::rsx
