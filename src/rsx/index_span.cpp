#include "index_span.h"

#include <algorithm>
#include <limits>

namespace cellforge::rsx {

namespace {

// The largest value the element type can hold. RPCS3 seeds its minimum with
// `index_limit<T>()` so the first real element always lowers it, and substitutes
// the same value for a restart marker so the marker cannot widen the span.
u32 index_limit(IndexArrayType type)
{
	return type == IndexArrayType::u16 ? std::numeric_limits<u16>::max()
	                                   : std::numeric_limits<u32>::max();
}

// Reads one big-endian element, which is how the guest wrote it. Elements
// narrower than four bytes are zero-extended.
u32 read_element(const std::byte* p, u32 size)
{
	u32 value = 0;
	for (u32 i = 0; i < size; ++i)
	{
		value = (value << 8) | static_cast<u8>(p[i]);
	}
	return value;
}

} // namespace

IndexScan scan_index_elements(std::span<const std::byte> indices, IndexArrayType type, u32 count,
                              bool restart_enabled, u32 restart_index)
{
	IndexScan scan;

	const u32 elem_size = index_type_size(type);
	if (elem_size == 0)
	{
		return scan;
	}

	// A draw that asked for more elements than the span holds stops at the end
	// of the span; the caller is told how far the scan actually got.
	const u64 available = indices.size() / elem_size;
	const u32 to_read = static_cast<u32>(std::min<u64>(count, available));

	scan.min_index = index_limit(type);
	scan.max_index = 0;

	for (u32 i = 0; i < to_read; ++i)
	{
		const u32 value = read_element(indices.data() + static_cast<std::size_t>(i) * elem_size, elem_size);
		++scan.element_count;

		if (restart_enabled && value == restart_index)
		{
			scan.uses_restart = true;
			continue;
		}

		if (value < scan.min_index)
		{
			scan.min_index = value;
		}
		if (value > scan.max_index)
		{
			scan.max_index = value;
		}
		scan.has_vertex = true;	}

	// The sentinel minimum would otherwise leak out as a real index.
	if (!scan.has_vertex)
	{
		scan.min_index = 0;
	}
	return scan;
}

RebasedIndexRange rebase_index_scan(const IndexScan& scan, u32 index_base_offset, bool rebase)
{
	RebasedIndexRange out;
	if (!scan.has_vertex)
	{
		return out;
	}

	// The span is measured on the raw values, before any rebase.
	out.vertex_count = scan.max_index - scan.min_index + 1;
	out.index_base = scan.min_index;
	out.vertex_base = rebase ? get_index_from_base(scan.min_index, index_base_offset) : scan.min_index;
	out.valid = true;
	return out;
}

std::optional<VertexDataWindow> vertex_data_window(const RebasedIndexRange& range, u32 attribute_stride)
{
	if (!range.valid || attribute_stride == 0)
	{
		return std::nullopt;
	}

	const u64 first = static_cast<u64>(range.vertex_base) * attribute_stride;
	const u64 size = static_cast<u64>(range.vertex_count) * attribute_stride;
	if (first + size > std::numeric_limits<u32>::max())
	{
		return std::nullopt;
	}

	VertexDataWindow window;
	window.first = static_cast<u32>(first);
	window.size = static_cast<u32>(size);
	window.valid = true;
	return window;
}

} // namespace cellforge::rsx
