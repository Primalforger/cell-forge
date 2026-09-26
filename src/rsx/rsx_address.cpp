#include "rsx_address.h"

namespace cellforge::rsx {

RsxIomapTable::RsxIomapTable()
{
	ea_.fill(kIomapUnmapped);
}

u32 RsxIomapTable::get_addr(u32 offs) const
{
	// The page base OR-ed with the in-page offset. An unmapped page holds
	// 0xFFFFFFFF, so this reproduces it and the mapping test and the address
	// computation are the same expression.
	return ea_[offs >> kIomapPageShift] | (offs & kIomapPageMask);
}

void RsxIomapTable::map_pages(u32 page, u32 base, u32 count)
{
	for (u32 i = 0; i < count; ++i)
	{
		const u32 index = page + i;
		if (index >= kIomapPageCount)
		{
			break;
		}
		ea_[index] = base + i * kIomapPageSize;
	}
}

void RsxIomapTable::unmap_all()
{
	ea_.fill(kIomapUnmapped);
}

u32 get_vertex_offset_from_base(u32 vert_data_base_offset, u32 vert_base_offset)
{
	// The mask is 28 bits, and the wrap is load-bearing: the reference notes it
	// is seen happening heavily in R&C games.
	return (vert_data_base_offset + vert_base_offset) & kVertexOffsetMask;
}

u32 get_index_from_base(u32 index, u32 index_base)
{
	return (index + index_base) & kIndexOffsetMask;
}

std::optional<u32> resolve_address(u32 offset, MemoryLocation location, u32 size_to_check, const AddressContext& ctx)
{
	if (location == MemoryLocation::local)
	{
		// Local memory is a fixed window, bounds-checked against the configured
		// size.
		if (offset < ctx.local_mem_size && ctx.local_mem_size - offset >= size_to_check)
		{
			return kLocalMemBase + offset;
		}
		return std::nullopt;
	}

	// Main memory goes through the page table.
	if (ctx.iomap == nullptr)
	{
		return std::nullopt;
	}

	// Note the reference short-circuits the main-memory size check for accesses
	// of one byte or less, so a zero-length probe is not bounds-checked here.
	if (!(size_to_check <= 1 || (offset < ctx.main_mem_size && ctx.main_mem_size - offset >= size_to_check)))
	{
		return std::nullopt;
	}

	const u32 ea = ctx.iomap->get_addr(offset);
	if (ea == kIomapUnmapped)
	{
		return std::nullopt;
	}

	// Walk 1 MiB steps to confirm the whole range is mapped. The first step is
	// skipped because the page holding `offset` is already known to be mapped.
	bool ok = true;
	for (u32 step = kIomapPageSize; step < size_to_check + (offset & kIomapPageMask); step += kIomapPageSize)
	{
		if (ctx.iomap->get_addr(offset + step) == kIomapUnmapped)
		{
			ok = false;
			break;
		}
	}
	if (!ok)
	{
		return std::nullopt;
	}

	// The reference then validates the host range, which belongs to the memory
	// subsystem; callers supply it or accept the address as-is.
	if (size_to_check == 0 || !ctx.host_range_valid || ctx.host_range_valid(ea, size_to_check))
	{
		return ea;
	}
	return std::nullopt;
}

std::optional<u32> resolve_vertex_address(u32 vert_data_base_offset, u32 block_base_offset,
                                          MemoryLocation location, u32 size_to_check, const AddressContext& ctx)
{
	const u32 offset = get_vertex_offset_from_base(vert_data_base_offset, block_base_offset);
	return resolve_address(offset, location, size_to_check, ctx);
}

} // namespace cellforge::rsx
