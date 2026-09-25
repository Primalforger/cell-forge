#pragma once

#include <array>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <memory>

namespace cellforge::memory {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// Simplified PS3 memory architecture for the reference emulator.
//
// The system has a single 32-bit effective-address (EA) space. For the
// reference model only main RAM is reachable through it:
//
//   [0x00000000, 0x10000000)  ->  256 MiB XDR main memory
//
// SPU local stores are NOT aliased into EA in this phase (`vm`-style MMIO and
// shared-local-storage mappings are out of scope), so DMA targets must lie in
// main memory.
//
// Bounds are caller-checked via `valid()`/`ptr()`; out-of-range access returns
// nullptr so the MFC layer can fault deterministically. The 256 MiB image is
// heap-allocated so a MemorySpace can live on the C++ stack safely.
class MemorySpace
{
public:
	static constexpr u64 kRamSize = 0x10000000ull; // 256 MiB

	MemorySpace()
		: ram_(new u8[kRamSize])
	{
		clear();
	}

	// Returns a writable pointer to the given effective address, or nullptr if
	// the address is outside main RAM.
	u8* ptr(u32 ea) noexcept
	{
		return ea < kRamSize ? raw() + ea : nullptr;
	}

	const u8* cptr(u32 ea) const noexcept
	{
		return ea < kRamSize ? raw() + ea : nullptr;
	}

	bool valid(u32 ea, u32 size) const noexcept
	{
		// 64-bit arithmetic: a u32 `ea + size` wraps (0xfffffff0 + 16 == 15) and
		// would report a window spanning the top of the space as valid.
		return static_cast<u64>(ea) + static_cast<u64>(size) <= kRamSize;
	}

	u8* raw() noexcept
	{
		return ram_.get();
	}

	const u8* raw() const noexcept
	{
		return ram_.get();
	}

	void clear() noexcept
	{
		std::memset(ram_.get(), 0, kRamSize);
		rsv_valid = false;
		rsv_ea = 0;
	}

	// ---- reservation (LLR) support ---------------------------------------
	//
	// Mirrors the SPU/MFC LLR semantics: GETLLAR establishes a reservation on a
	// 128-byte cache line; PUTLLC only writes if the stored data still matches
	// the memory image, otherwise the reservation is lost.

	void reserve(u32 ea) noexcept
	{
		rsv_valid = true;
		rsv_ea = ea & ~0x7full; // 128-byte line
		if (rsv_ea < kRamSize)
		{
			std::memcpy(rsv_data.data(), raw() + rsv_ea, rsv_data.size());
		}
	}

	bool reservation_matches() const noexcept
	{
		if (!rsv_valid || rsv_ea >= kRamSize)
		{
			return false;
		}
		return std::memcmp(rsv_data.data(), raw() + rsv_ea, rsv_data.size()) == 0;
	}

	void reservation_clear() noexcept
	{
		rsv_valid = false;
	}

	bool reservation_valid() const noexcept
	{
		return rsv_valid;
	}

	u32 reservation_ea() const noexcept
	{
		return rsv_ea;
	}

private:
	std::unique_ptr<u8[]> ram_;
	bool rsv_valid = false;
	u32 rsv_ea = 0;
	std::array<u8, 128> rsv_data{};
};

} // namespace cellforge::memory