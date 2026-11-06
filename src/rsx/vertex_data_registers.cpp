#include "vertex_data_registers.h"

#include <bit>
#include <cstdint>

#include "interleaved_layout.h"

namespace cellforge::rsx {

namespace {

u32 bswap32(u32 value)
{
	return ((value & 0x000000ffu) << 24) |
	       ((value & 0x0000ff00u) << 8) |
	       ((value & 0x00ff0000u) >> 8) |
	       ((value & 0xff000000u) >> 24);
}

std::int32_t sext16(u32 value)
{
	return static_cast<std::int32_t>(static_cast<std::int16_t>(value & 0xffffu));
}

// nv4097.h `set_vertex_data_impl` converts the little-endian register value to
// big-endian layout by byte-reversing within each element's own width, and
// then re-stacking the 16-bit components.
u32 to_stored(u32 arg, u32 element_bytes)
{
	if (element_bytes == 4)
	{
		// Single 32-bit component: full reverse.
		return ((arg & 0x000000ffu) << 24) |
		       ((arg & 0x0000ff00u) << 8) |
		       ((arg & 0x00ff0000u) >> 8) |
		       ((arg & 0xff000000u) >> 24);
	}
	if (element_bytes == 2)
	{
		// Two 16-bit components packed in one word. The reference does
		// swap_halves(byteswap32(arg)), so each component is byte-reversed and
		// the two are exchanged: the original high half ends up in the high
		// half of the stored word.
		const u16 lo = static_cast<u16>(arg & 0xffffu);
		const u16 hi = static_cast<u16>(arg >> 16);
		const u16 lo_be = static_cast<u16>(((lo & 0x00ffu) << 8) | (lo >> 8));
		const u16 hi_be = static_cast<u16>(((hi & 0x00ffu) << 8) | (hi >> 8));
		return (static_cast<u32>(hi_be) << 16) | static_cast<u32>(lo_be);
	}
	// Single-byte components are already in stored order.
	return arg;
}

} // namespace

std::optional<VertexDataMethodInfo> vertex_data_method_info(VertexDataMethod method)
{
	VertexDataMethodInfo info;
	info.method = method;

	switch (method)
	{
	case VertexDataMethod::data4ub:
		// u8 maps to `ub` (unorm8), not the ub256 integer type.
		info.type = VertexBaseType::unorm8;
		info.component_count = 4;
		info.register_count = 4;
		info.element_bytes = 1;
		info.components_per_arg = 4;
		break;
	case VertexDataMethod::data1f:
		info.type = VertexBaseType::float32;
		info.component_count = 1;
		info.register_count = 1;
		info.element_bytes = 4;
		info.components_per_arg = 1;
		break;
	case VertexDataMethod::data2f:
		info.type = VertexBaseType::float32;
		info.component_count = 2;
		info.register_count = 2;
		info.element_bytes = 4;
		info.components_per_arg = 1;
		break;
	case VertexDataMethod::data3f:
		// Padded to four registers: alignment is only 1, 2 or 4.
		info.type = VertexBaseType::float32;
		info.component_count = 3;
		info.register_count = 4;
		info.element_bytes = 4;
		info.components_per_arg = 1;
		break;
	case VertexDataMethod::data4f:
		info.type = VertexBaseType::float32;
		info.component_count = 4;
		info.register_count = 4;
		info.element_bytes = 4;
		info.components_per_arg = 1;
		break;
	case VertexDataMethod::data2s:
		info.type = VertexBaseType::sint16;
		info.component_count = 2;
		info.register_count = 2;
		info.element_bytes = 2;
		info.components_per_arg = 2;
		break;
	case VertexDataMethod::data4s:
		info.type = VertexBaseType::sint16;
		info.component_count = 4;
		info.register_count = 4;
		info.element_bytes = 2;
		info.components_per_arg = 2;
		break;
	case VertexDataMethod::scaled4s:
		info.type = VertexBaseType::snorm16;
		info.component_count = 4;
		info.register_count = 4;
		info.element_bytes = 2;
		info.components_per_arg = 2;
		break;
	default:
		return std::nullopt;
	}

	// (register_count * sizeof(type)) / sizeof(u32)
	info.registers_per_index = (info.register_count * info.element_bytes) / sizeof(u32);
	return info;
}

std::optional<DecodedVertexData> decode_vertex_data_register(VertexDataMethod method, u32 reg_index, u32 arg)
{
	const auto info_opt = vertex_data_method_info(method);
	if (!info_opt)
	{
		return std::nullopt;
	}
	const VertexDataMethodInfo& info = *info_opt;

	DecodedVertexData out;
	out.method = method;
	out.info = info;
	out.attribute_index = reg_index / info.registers_per_index;
	out.vertex_subreg = reg_index % info.registers_per_index;

	// A write to a padding slot carries nothing. Only data3f has one.
	const u32 data_slots = info.component_count / info.components_per_arg;
	if (out.vertex_subreg >= data_slots)
	{
		out.is_padding = true;
		out.components_delivered = 0;
		return out;
	}

	if (info.element_bytes == 1)
	{
		// All components live in the single word, in memory order.
		for (u32 i = 0; i < info.components_per_arg && i < 4; ++i)
		{
			out.components[i] = (arg >> (8 * i)) & 0xffu;
		}
		out.components_delivered = info.components_per_arg;
		return out;
	}

	const u32 stored = to_stored(arg, info.element_bytes);
	if (info.components_per_arg == 1)
	{
		out.components[0] = stored;
		out.components_delivered = 1;
		return out;
	}

	// Two 16-bit components. The stored word is a big-endian u32, so read
	// left to right: the high half is component 0, the low half component 1.
	out.components[0] = (stored >> 16) & 0xffffu;
	out.components[1] = stored & 0xffffu;
	out.components_delivered = 2;
	return out;
}

std::optional<VertexDataRegisterRange> vertex_data_register_range(u32 reg)
{
	static constexpr VertexDataRegisterRange ranges[] = {
		{ VertexDataMethod::data4ub, kRegVertexData4Ub, kVertexAttributeCount },
		{ VertexDataMethod::data1f, kRegVertexData1F, kVertexAttributeCount },
		{ VertexDataMethod::data2f, kRegVertexData2F, kVertexAttributeCount * 2u },
		{ VertexDataMethod::data3f, kRegVertexData3F, kVertexAttributeCount * 4u },
		{ VertexDataMethod::data4f, kRegVertexData4F, kVertexAttributeCount * 4u },
		{ VertexDataMethod::data2s, kRegVertexData2S, kVertexAttributeCount },
		{ VertexDataMethod::data4s, kRegVertexData4S, kVertexAttributeCount * 2u },
		{ VertexDataMethod::scaled4s, kRegVertexDataScaled4S, kVertexAttributeCount * 2u },
	};
	for (const VertexDataRegisterRange& range : ranges)
	{
		if (reg >= range.base_register && reg < range.base_register + range.register_count * 4u)
		{
			return range;
		}
	}
	return std::nullopt;
}

void RegisterVertexAttribute::apply(const DecodedVertexData& decoded)
{
	if (decoded.is_padding || decoded.components_delivered == 0)
	{
		return;
	}

	const u32 first = decoded.vertex_subreg * decoded.info.components_per_arg;
	for (u32 i = 0; i < decoded.components_delivered; ++i)
	{
		if (first + i < components.size())
		{
			components[first + i] = decoded.components[i];
		}
	}
	present = true;
	method = decoded.method;
	info = decoded.info;
}

std::optional<std::array<float, 4>> RegisterVertexAttribute::as_floats() const
{
	if (!present)
	{
		return std::nullopt;
	}

	std::array<float, 4> out{ 0.0f, 0.0f, 0.0f, 1.0f };
	for (u32 i = 0; i < info.component_count && i < out.size(); ++i)
	{
		const u32 raw = components[i];
		switch (info.type)
		{
		case VertexBaseType::float32:
			out[i] = std::bit_cast<float>(bswap32(raw));
			break;
		case VertexBaseType::unorm8:
			out[i] = static_cast<float>(raw & 0xffu) / 255.0f;
			break;
		case VertexBaseType::uint8:
			out[i] = static_cast<float>(raw & 0xffu);
			break;
		case VertexBaseType::sint16:
			out[i] = static_cast<float>(sext16(raw));
			break;
		case VertexBaseType::snorm16:
			out[i] = (static_cast<float>(sext16(raw)) + 0.5f) / 32767.5f;
			break;
		default:
			out[i] = 0.0f;
			break;
		}
	}
	return out;
}

} // namespace cellforge::rsx
