#include "draw_consumer.h"

namespace cellforge::rsx {

std::vector<u32> read_range_indices(const AddressContext& ctx, const ResolvedRange& range, IndexArrayType type)
{
	std::vector<u32> values;
	if (range.count == 0)
	{
		return values;
	}

	if (range.first_index_ea)
	{
		if (!ctx.read_bytes)
		{
			return values;
		}
		const u32 type_size = index_type_size(type);
		values.reserve(range.count);
		for (u32 i = 0; i < range.count; ++i)
		{
			// 64-bit: a long draw against a large base can pass the 32-bit space.
			const u64 ea = static_cast<u64>(*range.first_index_ea) + static_cast<u64>(i) * type_size;
			u8 buf[4] = {0, 0, 0, 0};
			if (ea > 0xFFFFFFFFull || !ctx.read_bytes(static_cast<u32>(ea), type_size, buf))
			{
				break;
			}
			u32 value = 0;
			for (u32 b = 0; b < type_size; ++b)
			{
				value = (value << 8) | buf[b];
			}
			values.push_back(value);
		}
		return values;
	}

	// Not indexed: the reference builds the sequential range with `iota`, the
	// draw's base offset being the renderer's concern rather than the index list's.
	values.reserve(range.count);
	for (u32 i = 0; i < range.count; ++i)
	{
		values.push_back(i);
	}
	return values;
}

AssembledPrimitives consume_draw_range(const AddressContext& ctx, const ResolvedRange& range, IndexArrayType type,
                                       PrimitiveType primitive, bool restart_enabled, u32 restart_index)
{
	const std::vector<u32> values = read_range_indices(ctx, range, type);
	return assemble_primitives(primitive, values, type, restart_enabled, restart_index);
}

} // namespace cellforge::rsx
