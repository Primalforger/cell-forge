#include "vertex_stream.h"

namespace cellforge::rsx {

std::optional<DecodedVertexStream> read_vertex_attribute_stream(const AddressContext& ctx, u32 block_ea, u32 vertex_count,
                                                                const VertexAttribute& layout)
{
	if (vertex_count == 0 || layout.stride == 0 || !ctx.read_bytes)
	{
		return std::nullopt;
	}

	const u64 span64 = static_cast<u64>(layout.stride) * vertex_count;
	if (span64 > 0xFFFFFFFFull)
	{
		return std::nullopt;
	}
	const u32 span = static_cast<u32>(span64);

	// Pull the whole block out first. Fetching from a single host copy keeps the
	// per-vertex work independent of the callback and makes an unreadable block a
	// single, clean failure.
	std::vector<u8> bytes(span);
	if (!ctx.read_bytes(block_ea, span, bytes.data()))
	{
		return std::nullopt;
	}

	VertexAttribute attr = layout;
	attr.data = bytes.data();
	attr.data_size = span;

	DecodedVertexStream out;
	out.vertex_count = vertex_count;
	out.values.reserve(vertex_count);

	for (u32 v = 0; v < vertex_count; ++v)
	{
		const auto fetched = fetch_vertex_attribute(attr, v);
		if (!fetched)
		{
			return std::nullopt;
		}
		const auto unpacked = unpack_vertex_attribute(*fetched, attr.type, attr.size);
		if (!unpacked)
		{
			return std::nullopt;
		}
		out.values.push_back(*unpacked);
	}

	return out;
}

} // namespace cellforge::rsx
