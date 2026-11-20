#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>

#include "memory_space.h"

namespace cellforge::memory {

enum class MemoryRegionKind
{
	ram,
	rsx_local,
	unmapped,
	spu_local_store,
	spu_registers,
	spu_unsupported_slot,
};

struct MemoryRegion
{
	MemoryRegionKind kind = MemoryRegionKind::unmapped;
	u32 slot = 0;
};

inline MemoryRegion memory_region(u32 ea)
{
	if (ea < MemorySpace::kRamSize)
	{
		return {MemoryRegionKind::ram, 0};
	}
	u32 local_offset = 0;
	if (MemorySpace::in_local_memory(ea, local_offset))
	{
		return {MemoryRegionKind::rsx_local, 0};
	}
	if (ea < kRawSpuBase)
	{
		return {MemoryRegionKind::unmapped, 0};
	}
	const u32 relative = ea - kRawSpuBase;
	const u32 slot = relative / kRawSpuOffset;
	if (slot >= MemorySpace::kMmioSlots)
	{
		return {MemoryRegionKind::spu_unsupported_slot, slot};
	}
	const u32 slot_offset = relative % kRawSpuOffset;
	const MemoryRegionKind kind = slot_offset < kSpuLsSize ? MemoryRegionKind::spu_local_store
	                                                       : MemoryRegionKind::spu_registers;
	return {kind, slot};
}

inline std::string hex32(u32 value)
{
	std::ostringstream out;
	out << std::hex << std::nouppercase << std::setw(8) << std::setfill('0') << value;
	return out.str();
}

inline std::string region_label(const MemoryRegion& region, const MemorySpace& mem)
{
	std::ostringstream out;
	switch (region.kind)
	{
	case MemoryRegionKind::ram:
		return "ram";
	case MemoryRegionKind::rsx_local:
		return "rsx local memory";
	case MemoryRegionKind::unmapped:
		return "unmapped";
	case MemoryRegionKind::spu_unsupported_slot:
		out << "rawspu" << region.slot << " (unsupported slot)";
		return out.str();
	case MemoryRegionKind::spu_local_store:
		out << "rawspu" << region.slot << " local store";
		if (mem.local_store(region.slot) == nullptr)
		{
			out << " (unmapped)";
		}
		return out.str();
	case MemoryRegionKind::spu_registers:
		out << "rawspu" << region.slot << " registers";
		return out.str();
	}
	return "unknown";
}

inline std::string hex_byte(u8 value)
{
	constexpr char digits[] = "0123456789abcdef";
	std::string text(2, '0');
	text[0] = digits[value >> 4];
	text[1] = digits[value & 0x0fu];
	return text;
}

inline std::string memory_dump(const MemorySpace& mem, u32 start, u32 bytes,
                               std::size_t max_lines = 16)
{
	constexpr std::size_t kBytesPerLine = 16;
	constexpr std::size_t kLabelWidth = 30;
	const std::size_t line_count = std::min<std::size_t>(max_lines, 16);
	const u64 available = 0x1'0000'0000ull - static_cast<u64>(start);
	const u64 bounded = std::min<u64>(static_cast<u64>(bytes), available);
	const u64 shown = std::min<u64>(bounded, static_cast<u64>(line_count) * kBytesPerLine);
	const bool truncated = shown < static_cast<u64>(bytes);

	std::ostringstream out;
	out << "memory: start=0x" << hex32(start) << " bytes=" << bytes << " shown=" << shown
	    << " lines=" << (shown == 0 ? 0 : (shown + kBytesPerLine - 1) / kBytesPerLine) << '\n';

	for (u64 offset = 0; offset < shown; offset += kBytesPerLine)
	{
		const u32 row_ea = static_cast<u32>(static_cast<u64>(start) + offset);
		const std::size_t row_bytes = static_cast<std::size_t>(
		    std::min<u64>(kBytesPerLine, shown - offset));
		const MemoryRegion region = memory_region(row_ea);
		const std::string label = region_label(region, mem);
		out << "0x" << hex32(row_ea) << ' ' << std::left << std::setw(kLabelWidth) << label
		    << std::right;

		if (region.kind == MemoryRegionKind::spu_registers ||
		    region.kind == MemoryRegionKind::spu_unsupported_slot)
		{
			out << "device=" << (mem.mmio(region.slot) != nullptr ? "attached" : "none")
			    << " reads=skipped\n";
			continue;
		}

		std::array<u8, kBytesPerLine> data{};
		std::array<bool, kBytesPerLine> readable{};
		for (std::size_t i = 0; i < row_bytes; ++i)
		{
			const u32 ea = static_cast<u32>(static_cast<u64>(row_ea) + i);
			const u8* p = nullptr;
			switch (region.kind)
			{
			case MemoryRegionKind::ram:
			case MemoryRegionKind::rsx_local:
				p = mem.cptr(ea);
				break;
			case MemoryRegionKind::spu_local_store:
				p = mem.window_cptr(ea, 1);
				break;
			default:
				break;
			}
			if (p != nullptr)
			{
				data[i] = *p;
				readable[i] = true;
			}
		}

		std::string bytes_text;
		std::string ascii_text;
		for (std::size_t i = 0; i < kBytesPerLine; ++i)
		{
			if (i < row_bytes && readable[i])
			{
				bytes_text += hex_byte(data[i]);
			}
			else
			{
				bytes_text += "??";
			}
			bytes_text += ' ';

			if (i < row_bytes && readable[i])
			{
				const u8 value = data[i];
				ascii_text += value >= 0x20u && value <= 0x7eu ? static_cast<char>(value) : '.';
			}
			else
			{
				ascii_text += ' ';
			}
		}

		std::string words_text;
		for (std::size_t word = 0; word < kBytesPerLine / 4; ++word)
		{
			if (word != 0)
			{
				words_text += ' ';
			}
			bool complete = true;
			for (std::size_t i = 0; i < 4; ++i)
			{
				const std::size_t at = word * 4 + i;
				if (at >= row_bytes || !readable[at])
				{
					complete = false;
				}
			}
			if (!complete)
			{
				words_text += "????????";
				continue;
			}
			u32 value = 0;
			for (std::size_t i = 0; i < 4; ++i)
			{
				value = (value << 8) | data[word * 4 + i];
			}
			words_text += "0x" + hex32(value);
		}

		out << bytes_text << ' ' << words_text << " |" << ascii_text << "|\n";
	}

	if (truncated)
	{
		out << "... truncated (shown=" << shown << " of " << bytes << " bytes) ...\n";
	}
	return out.str();
}

} // namespace cellforge::memory
