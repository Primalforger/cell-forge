#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>

namespace cellforge::rsx {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ---------------------------------------------------------------------------
// RSX address resolution.
//
// Vertex and index offsets are *not* guest addresses. The GPU adds a base
// offset, masks the result, and only then translates it into a real address
// through a memory-location switch. Three separate transforms are involved and
// each has its own surprise:
//
// 1. The base offset is added and masked to **28 bits**
//    (rsx_utils.h get_vertex_offset_from_base). The wrap is not a bug: the
//    reference notes it is "seen happening heavily in R&C games", so an offset
//    that runs past 0x0FFFFFFF genuinely wraps back to zero rather than
//    failing. Masking to 31 bits instead would put the buffer in the wrong
//    place for those titles.
//
// 2. Indices mask to **20 bits** (get_index_from_base), a different width from
//    vertex offsets. Reusing one mask for both is silently wrong.
//
// 3. Local RSX memory lives at a fixed base, while main memory goes through a
//    page table. The base is rsx::constants::local_mem_base = 0xC0000000
//    (rsx_utils.h, commented "known as constant") -- this is the value the
//    README previously listed as unverified.
//
// The page table (`rsx_iomap_table`) is 4096 entries at 1 MiB granularity
// covering the whole 32-bit space, and `get_addr` reconstructs an address as
// `ea[offset >> 20] | (offset & 0xFFFFF)`. An unmapped page is stored as
// 0xFFFFFFFF, which OR-ing reproduces exactly, so the "is it mapped" test and
// the address computation are the same expression.
// ---------------------------------------------------------------------------

// rsx::constants::local_mem_base
inline constexpr u32 kLocalMemBase = 0xC0000000u;

inline constexpr u32 kVertexOffsetMask = 0x0FFFFFFFu; // 28 bits
inline constexpr u32 kIndexOffsetMask = 0x000FFFFFu;  // 20 bits

inline constexpr u32 kIomapPageShift = 20;                        // 1 MiB
inline constexpr u32 kIomapPageSize = 1u << kIomapPageShift;
inline constexpr u32 kIomapPageCount = 4096;                       // 4 GiB
inline constexpr u32 kIomapPageMask = kIomapPageSize - 1;
inline constexpr u32 kIomapUnmapped = 0xFFFFFFFFu;

// CELL_GCM_LOCATION_LOCAL / CELL_GCM_LOCATION_MAIN
enum class MemoryLocation : u32
{
	local = 0,
	main = 1,
};

// The RSX io map: a page base per 1 MiB of offset space.
class RsxIomapTable
{
public:
	RsxIomapTable();

	// Reconstructs the address for `offs`, or kIomapUnmapped when the page
	// holds no mapping.
	u32 get_addr(u32 offs) const;

	// Maps `count` consecutive pages starting at page index `page` to
	// consecutive addresses beginning at `ea`.
	void map_pages(u32 page, u32 ea, u32 count);

	void unmap_all();

	u32 page_count() const { return kIomapPageCount; }

private:
	std::array<u32, kIomapPageCount> ea_{};
};

// (vert_data_base_offset + vert_base_offset) & 0xFFFFFFF
u32 get_vertex_offset_from_base(u32 vert_data_base_offset, u32 vert_base_offset);

// (index + index_base) & 0xFFFFF
u32 get_index_from_base(u32 index, u32 index_base);

struct AddressContext
{
	// Configured local memory size, in bytes.
	u32 local_mem_size = 0;
	// Configured main memory size, in bytes.
	u32 main_mem_size = 0;
	const RsxIomapTable* iomap = nullptr;
	// Optional final host-validity check, standing in for vm::check_addr.
	// Returning false rejects the address.
	std::function<bool(u32 ea, u32 size)> host_range_valid;
	// Optional guest memory read, standing in for vm::read32 and friends.
	//
	// `size` bytes are copied from `ea` into `out` in guest order, so a
	// big-endian value arrives in the buffer as the guest wrote it and the
	// caller byteswaps. Returning false reports the range as not there, which
	// is how an unmapped page or a fault surfaces; callers treat it the same
	// way `host_range_valid` returning false is treated.
	//
	// This is a callback rather than a MemorySpace so the RSX library stays
	// free of emulator internals. It is only consulted by the paths that
	// actually fetch data -- address resolution never needs it, so a context
	// without one still resolves addresses.
	std::function<bool(u32 ea, u32 size, void* out)> read_bytes;
};

// Resolves one location to a real address, mirroring RSXThread.cpp
// `get_address`. `size_to_check` is the byte length of the access; zero skips
// the final range check.
std::optional<u32> resolve_address(u32 offset, MemoryLocation location, u32 size_to_check, const AddressContext& ctx);

// Convenience wrapper: applies the base offset and 28-bit mask first.
std::optional<u32> resolve_vertex_address(u32 vert_data_base_offset, u32 block_base_offset,
                                          MemoryLocation location, u32 size_to_check, const AddressContext& ctx);

} // namespace cellforge::rsx
