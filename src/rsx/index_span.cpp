#include "index_span.h"

#include <algorithm>
#include <array>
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

// One shared walk, driven either by a span or by guest memory.
//
// `read_element(i, value)` supplies the i-th index; returning false means the
// data ran out and ends the scan. Both entry points are the same loop, so the
// span overload stays the tested one and the memory overload inherits its
// behaviour rather than restating it.
template <typename ReadElement>
IndexScan scan_with(ReadElement&& read_element, u32 elem_size, IndexArrayType type, u32 count,
                    bool restart_enabled, u32 restart_index)
{
	IndexScan scan;
	if (elem_size == 0)
	{
		return scan;
	}

	scan.min_index = index_limit(type);

	for (u32 i = 0; i < count; ++i)
	{
		u32 value = 0;
		if (!read_element(i, value))
		{
			break;
		}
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
		scan.has_vertex = true;
	}

	// The sentinel minimum would otherwise leak out as a real index.
	if (!scan.has_vertex)
	{
		scan.min_index = 0;
	}
	return scan;
}

} // namespace

IndexScan scan_index_elements(std::span<const std::byte> indices, IndexArrayType type, u32 count,
                              bool restart_enabled, u32 restart_index)
{
	const u32 elem_size = index_type_size(type);
	const std::byte* base = indices.data();
	// A draw that asked for more elements than the span holds stops at the end
	// of the span; the caller is told how far the scan actually got.
	const u64 available = elem_size == 0 ? 0 : indices.size() / elem_size;

	return scan_with(
	    [base, available, elem_size](u32 i, u32& value) {
		    if (i >= available)
		    {
			    return false;
		    }
		    // Big-endian, the way the guest wrote it. Elements narrower than four
		    // bytes are zero-extended.
		    const std::byte* p = base + static_cast<std::size_t>(i) * elem_size;
		    value = 0;
		    for (u32 b = 0; b < elem_size; ++b)
		    {
			    value = (value << 8) | static_cast<u8>(p[b]);
		    }
		    return true;
	    },
	    elem_size, type, count, restart_enabled, restart_index);
}

IndexScan scan_index_elements(const AddressContext& ctx, u32 first_ea, IndexArrayType type, u32 count,
                              bool restart_enabled, u32 restart_index)
{
	const u32 elem_size = index_type_size(type);
	if (elem_size == 0 || !ctx.read_bytes)
	{
		return IndexScan{};
	}

	// Wide enough for any element width, and the bytes arrive in guest order.
	std::array<u8, 4> buffer{};

	return scan_with(
	    [&](u32 i, u32& value) {
		    const u64 ea = static_cast<u64>(first_ea) + static_cast<u64>(i) * elem_size;
		    // The address space is 32-bit, so a range that runs off the end has no
		    // address to read from.
		    if (ea + elem_size > std::numeric_limits<u32>::max())
		    {
			    return false;
		    }
		    if (!ctx.read_bytes(static_cast<u32>(ea), elem_size, buffer.data()))
		    {
			    return false;
		    }
		    value = 0;
		    for (u32 b = 0; b < elem_size; ++b)
		    {
			    value = (value << 8) | buffer[b];
		    }
		    return true;
	    },
	    elem_size, type, count, restart_enabled, restart_index);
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
