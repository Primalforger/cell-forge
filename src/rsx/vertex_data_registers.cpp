#include "vertex_data_registers.h"

namespace cellforge::rsx {

namespace {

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

} // namespace cellforge::rsx
