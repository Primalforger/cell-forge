#include "primitive_assembler.h"

namespace cellforge::rsx {

namespace {

// `index_limit<T>()`: all-ones for the index width.
u32 index_limit(IndexArrayType type)
{
	return type == IndexArrayType::u16 ? 0xFFFFu : 0xFFFFFFFFu;
}

// `min_max`: folds `value` into the running bounds and returns it, so a caller
// can write the same value it just accounted for.
u32 min_max(u32& min, u32& max, u32 value)
{
	if (value < min)
	{
		min = value;
	}
	if (value > max)
	{
		max = value;
	}
	return value;
}

// The restart rules for a type that is drawn as-is, i.e. `upload_untouched`.
// `disjointed` is whether the topology's primitives are independent; for those a
// restart marker is simply dropped, otherwise it has to survive (normalised to
// the index limit) so the strip still breaks on it.
void append_untouched(AssembledPrimitives& out, const std::vector<u32>& src, bool restart_enabled, u32 restart_index,
                      u32 sentinel, bool disjointed)
{
	u32 min = sentinel;
	u32 max = 0;

	for (u32 index : src)
	{
		if (restart_enabled && index == restart_index)
		{
			if (disjointed)
			{
				continue;
			}
			out.indices.push_back(sentinel);
			continue;
		}
		out.indices.push_back(min_max(min, max, index));
	}

	out.min_index = min;
	out.max_index = max;
}

// `expand_indexed_triangle_fan`: an anchor index followed by each subsequent
// index forms a triangle. A restart marker (re)arms the anchor.
void expand_fan(AssembledPrimitives& out, const std::vector<u32>& src, bool restart_enabled, u32 restart_index,
                u32 sentinel)
{
	u32 min = sentinel;
	u32 max = 0;

	bool needs_anchor = true;
	u32 anchor = sentinel;
	u32 last = sentinel;

	for (u32 index : src)
	{
		if (needs_anchor)
		{
			if (restart_enabled && index == restart_index)
			{
				continue;
			}
			anchor = min_max(min, max, index);
			needs_anchor = false;
			continue;
		}

		if (restart_enabled && index == restart_index)
		{
			needs_anchor = true;
			last = sentinel;
			continue;
		}

		if (last == sentinel)
		{
			last = min_max(min, max, index);
			continue;
		}

		out.indices.push_back(anchor);
		out.indices.push_back(last);
		out.indices.push_back(min_max(min, max, index));

		last = index;
	}

	out.min_index = min;
	out.max_index = max;
}

// `expand_indexed_quads`: each set of four indices becomes two triangles. A
// restart marker empties the set.
void expand_quads(AssembledPrimitives& out, const std::vector<u32>& src, bool restart_enabled, u32 restart_index,
                  u32 sentinel)
{
	u32 min = sentinel;
	u32 max = 0;

	u32 set_size = 0;
	u32 tmp[4] = {0, 0, 0, 0};

	for (u32 index : src)
	{
		if (restart_enabled && index == restart_index)
		{
			set_size = 0;
			continue;
		}

		tmp[set_size++] = min_max(min, max, index);

		if (set_size == 4)
		{
			out.indices.push_back(tmp[0]);
			out.indices.push_back(tmp[1]);
			out.indices.push_back(tmp[2]);
			out.indices.push_back(tmp[2]);
			out.indices.push_back(tmp[3]);
			out.indices.push_back(tmp[0]);
			set_size = 0;
		}
	}

	out.min_index = min;
	out.max_index = max;
}

} // namespace

bool is_primitive_native(PrimitiveType type)
{
	switch (type)
	{
	case PrimitiveType::points:
	case PrimitiveType::lines:
	case PrimitiveType::line_strip:
	case PrimitiveType::triangles:
	case PrimitiveType::triangle_strip:
	case PrimitiveType::quad_strip:
		return true;
	case PrimitiveType::line_loop:
	case PrimitiveType::polygon:
	case PrimitiveType::triangle_fan:
	case PrimitiveType::quads:
		return false;
	}
	return false;
}

u32 primitive_index_count(PrimitiveType type, u32 initial_index_count)
{
	if (is_primitive_native(type))
	{
		return initial_index_count;
	}

	switch (type)
	{
	case PrimitiveType::line_loop:
		return initial_index_count + 1;
	case PrimitiveType::polygon:
	case PrimitiveType::triangle_fan:
		// A fan of n indices is n-2 triangles. Guard the underflow the reference
		// leaves implicit: fewer than two indices cannot form a triangle.
		return initial_index_count < 2 ? 0u : (initial_index_count - 2u) * 3u;
	case PrimitiveType::quads:
		return (6u * initial_index_count) / 4u;
	default:
		return 0;
	}
}

AssembledPrimitives assemble_primitives(PrimitiveType type, const std::vector<u32>& src, IndexArrayType index_type,
                                        bool restart_enabled, u32 restart_index)
{
	AssembledPrimitives out;
	const u32 sentinel = index_limit(index_type);

	// For 16-bit indices a restart index above the representable range can never
	// match, so restart is turned off, as the reference does before dispatch.
	if (index_type == IndexArrayType::u16)
	{
		if (restart_index > 0xFFFFu)
		{
			restart_enabled = false;
		}
		else
		{
			restart_index &= 0xFFFFu;
		}
	}

	const bool disjointed = is_primitive_disjointed(type);

	if (!is_primitive_native(type))
	{
		switch (type)
		{
		case PrimitiveType::line_loop:
			// The strip, then the first index again to close the loop. The closing
			// index does not count toward the bounds, matching the reference.
			append_untouched(out, src, restart_enabled, restart_index, sentinel, disjointed);
			if (!src.empty())
			{
				out.indices.push_back(src[0]);
			}
			return out;
		case PrimitiveType::polygon:
		case PrimitiveType::triangle_fan:
			expand_fan(out, src, restart_enabled, restart_index, sentinel);
			return out;
		case PrimitiveType::quads:
			expand_quads(out, src, restart_enabled, restart_index, sentinel);
			return out;
		default:
			return out;
		}
	}

	append_untouched(out, src, restart_enabled, restart_index, sentinel, disjointed);
	return out;
}

} // namespace cellforge::rsx
