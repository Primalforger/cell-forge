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

// ---------------------------------------------------------------------------
// MMIO
// ---------------------------------------------------------------------------
//
// The only MMIO the reference implements is the RawSPU window. From
// `ppu_read_mmio_aware_u32` / `ppu_write_mmio_aware_u32`
// (`Emu/Cell/PPUThread.cpp:568-622`), which are the *only* MMIO-aware accessors
// in the tree -- the LLVM backend emits them under the names
// `__read_maybe_mmio32` / `__write_maybe_mmio32` (`PPUThread.cpp:4931-4932`) --
// the rules are:
//
//   ea < kRawSpuBase            ->  ordinary memory. Nothing else is special.
//   ea in [base, base + 0x40000) ->  the local store, and that case is
//                                    *deliberately* an empty branch upstream: a
//                                    RawSPU's LS really is guest memory, so it
//                                    falls through to the plain access. There it
//                                    works because the RawSPU maps its LS into the
//                                    VM at this address when the thread is created;
//                                    here it is served from a backing the slot can
//                                    be given (see `attach_local_store`), and an
//                                    address in that half with no backing is
//                                    `unmapped_local_store`.
//   otherwise                   ->  the slot's read_reg/write_reg. An offset
//                                    the thread does not implement throws
//                                    rather than reading RAM.
//
// Two consequences worth stating, because both are easy to get wrong:
//
//  - **Only 32-bit accesses are MMIO-aware.** There is no u8/u16/u64 variant in
//    the reference, so a byte load from a control register is an ordinary RAM
//    read there and is one here too. Widening this to every width would be a
//    divergence, and a plausible one, since a byte access to a real register
//    usually *is* how firmware pokes a status bit.
//  - **The window is above our RAM.** Main RAM ends at 0x10000000 and this
//    starts at 0xE0000000. The local-store half is served from the backing the
//    slot was given, so unlike upstream it does not "just work" for narrower and
//    wider accesses too -- those still go straight to RAM and fault, because only
//    the 32-bit accessors consult the window. When the backing is absent the half
//    is reported as `unmapped_local_store` rather than as a bad register offset,
//    because the two mean different things to whoever has to fix it: one is a
//    missing mapping, the other is a decode bug.

inline constexpr u32 kRawSpuBase = 0xE0000000u;   // SPUThread.h:174
inline constexpr u32 kRawSpuOffset = 0x00100000u; // SPUThread.h:175, per thread slot
inline constexpr u32 kSpuLsSize = 0x00040000u;     // SPUThread.h:139

// How a 32-bit access was resolved.
//
// The failure cases are enumerated rather than collapsed into a bool because the
// interesting bug in this layer is a control register that silently reads as
// zero, and "the device does not implement this offset" needs to be
// distinguishable from "nothing is attached to this slot" if that is ever going
// to be debuggable.
enum class AccessResult
{
	ok,                  // served from RAM, a register, or an attached local store
	out_of_range,        // not RAM, and not MMIO-mapped either
	unmapped_local_store, // the RawSPU local store, with no backing attached
	no_device,           // an MMIO slot with nothing attached to it
	unknown_register,    // attached, but it does not implement this offset
};

// A device occupying one MMIO slot.
//
// `read_reg`/`write_reg` take the *effective address*, not an offset into the
// slot, matching the reference signature. A device is expected to decode the
// address itself; that keeps a device able to span registers without the slot
// having to know anything about its layout.
class MmioDevice
{
public:
	virtual ~MmioDevice() = default;

	// Both return false for an address this device does not implement. That is
	// reported as `unknown_register`, never as a RAM read.
	virtual bool read_reg(u32 ea, u32& out) = 0;
	virtual bool write_reg(u32 ea, u32 value) = 0;
};

// Simplified PS3 memory architecture for the reference emulator.
//
// The system has a single 32-bit effective-address (EA) space:
//
//   [0x00000000, 0x10000000)  ->  256 MiB XDR main memory
//   [0xC0000000, 0xD0000000)  ->  256 MiB RSX local memory (VRAM)
//   [0xE0000000, 0x100000000) ->  RawSPU MMIO, one 1 MiB slot per thread
//
// The RSX local-memory window is the reference's `rsx::constants::local_mem_base`
// (`local_mem_range = address_range32::start_length(0xC0000000, 0x10000000)` in
// `Emu/RSX/Utils/rsx_utils.h`). It is a plain window in the same EA space the
// guest sees, so the PPU can write VRAM and the RSX can read it back; the gap
// between it and the RawSPU window stays unmapped.
//
// Only 32-bit accesses consult the MMIO window; see the note above `kRawSpuBase`.
// A RawSPU's local store is served when the slot has been given a backing with
// `attach_local_store`; shared-local-storage mappings and DMA into a local store
// are still out of scope, so DMA targets must lie in main memory.
//
// Bounds are caller-checked via `valid()`/`ptr()`; out-of-range access returns
// nullptr so the MFC layer can fault deterministically. Both images are
// heap-allocated so a MemorySpace can live on the C++ stack safely.
class MemorySpace
{
public:
	static constexpr u64 kRamSize = 0x10000000ull; // 256 MiB main memory

	// RSX local memory (VRAM): base and size, confirmed against the reference.
	static constexpr u32 kLocalMemoryBase = 0xC0000000u;
	static constexpr u32 kLocalMemorySize = 0x10000000u; // 256 MiB

	MemorySpace()
		: ram_(new u8[kRamSize])
		, local_(new u8[kLocalMemorySize])
	{
		clear();
	}

	// True when `ea` lies in the RSX local-memory window, and how far in it is.
	static bool in_local_memory(u32 ea, u32& offset) noexcept
	{
		if (ea >= kLocalMemoryBase && static_cast<u32>(ea - kLocalMemoryBase) < kLocalMemorySize)
		{
			offset = ea - kLocalMemoryBase;
			return true;
		}
		return false;
	}

	// Returns a writable pointer to the given effective address, or nullptr if
	// the address is outside main RAM and RSX local memory.
	u8* ptr(u32 ea) noexcept
	{
		if (ea < kRamSize)
		{
			return raw() + ea;
		}
		u32 offset = 0;
		return in_local_memory(ea, offset) ? local_raw() + offset : nullptr;
	}

	const u8* cptr(u32 ea) const noexcept
	{
		if (ea < kRamSize)
		{
			return raw() + ea;
		}
		u32 offset = 0;
		return in_local_memory(ea, offset) ? local_raw() + offset : nullptr;
	}

	bool valid(u32 ea, u32 size) const noexcept
	{
		// 64-bit arithmetic: a u32 `ea + size` wraps (0xfffffff0 + 16 == 15) and
		// would report a window spanning the top of the space as valid.
		const u64 end = static_cast<u64>(ea) + static_cast<u64>(size);
		if (end <= kRamSize)
		{
			return true;
		}
		return static_cast<u64>(ea) >= kLocalMemoryBase &&
		       end <= static_cast<u64>(kLocalMemoryBase) + kLocalMemorySize;
	}

	u8* raw() noexcept
	{
		return ram_.get();
	}

	const u8* raw() const noexcept
	{
		return ram_.get();
	}

	u8* local_raw() noexcept
	{
		return local_.get();
	}

	const u8* local_raw() const noexcept
	{
		return local_.get();
	}

	void clear() noexcept
	{
		std::memset(ram_.get(), 0, kRamSize);
		std::memset(local_.get(), 0, kLocalMemorySize);
		clear_reservations();
	}

	// ---- reservation (LLR) support ---------------------------------------
	//
	// Mirrors the SPU/MFC LLR semantics: GETLLAR establishes a reservation on a
	// 128-byte cache line; PUTLLC only writes if the stored data still matches
	// the memory image, otherwise the reservation is lost.

	static constexpr u32 kPpuReservationId = 8;

	void reserve(u32 ea) noexcept { reserve(ea, 0); }
	void reserve(u32 ea, u32 id) noexcept
	{
		Reservation& r = reservation(id);
		r.valid = true;
		r.ea = ea & ~0x7full;
		if (r.ea < kRamSize)
		{
			std::memcpy(r.data.data(), raw() + r.ea, r.data.size());
		}
	}

	bool reservation_matches() const noexcept { return reservation_matches(0); }
	bool reservation_matches(u32 id) const noexcept
	{
		const Reservation& r = reservation(id);
		if (!r.valid || r.ea >= kRamSize)
		{
			return false;
		}
		return std::memcmp(r.data.data(), raw() + r.ea, r.data.size()) == 0;
	}

	void reservation_clear() noexcept { reservation_clear(0); }
	void reservation_clear(u32 id) noexcept { reservation(id).valid = false; }

	bool reservation_valid() const noexcept { return reservation_valid(0); }
	bool reservation_valid(u32 id) const noexcept { return reservation(id).valid; }

	u32 reservation_ea() const noexcept { return reservation_ea(0); }
	u32 reservation_ea(u32 id) const noexcept { return reservation(id).ea; }

	void clear_reservations() noexcept
	{
		for (auto& r : reservations_)
		{
			r = {};
		}
	}

	// ---- MMIO ---------------------------------------------------------------
	//
	// The decode is a function of the address alone, so it is exposed separately
	// from the accessors: it is worth testing on its own, and a caller building a
	// view of the address space wants to ask "what is this address?" without
	// performing a read.

	// Number of slots we can hold devices for. The *address* decode supports 512
	// (the window runs to the top of the 32-bit space), but a machine with more
	// RawSPUs than this is not a configuration worth supporting yet, and an
	// oversized fixed array in the hottest struct in the emulator is a worse
	// trade than an explicit limit.
	static constexpr u32 kMmioSlots = 8;

	// Binds `device` to `slot`, replacing whatever was there. `slot` must be
	// below `kMmioSlots`; anything else is ignored rather than clamped, because a
	// clamped slot would silently answer for the wrong device.
	//
	// Borrowed, not owned: a device is typically a PPU-visible SPU that the
	// machine owns, and tying its lifetime to the address space would be backwards.
	void attach_mmio(u32 slot, MmioDevice* device) noexcept
	{
		if (slot < kMmioSlots)
		{
			mmio_[slot] = device;
		}
	}

	MmioDevice* mmio(u32 slot) const noexcept
	{
		return slot < kMmioSlots ? mmio_[slot] : nullptr;
	}

	// Binds a slot's local store to `data`, which must point at `kSpuLsSize`
	// bytes. Borrowed, like `attach_mmio`: the store belongs to the SPU the slot
	// stands for, and tying its lifetime to the address space would be backwards.
	// Unlike the register half this is a plain memory mapping, so it is a separate
	// attachment rather than something an `MmioDevice` serves -- upstream maps the
	// RawSPU's LS into the VM itself, independently of its register window.
	void attach_local_store(u32 slot, u8* data) noexcept
	{
		if (slot < kMmioSlots)
		{
			ls_[slot] = data;
		}
	}

	u8* local_store(u32 slot) const noexcept
	{
		return slot < kMmioSlots ? ls_[slot] : nullptr;
	}

	// A backing pointer for an access of `size` bytes at `ea` when the whole
	// access lies in the local-store half of a slot that has a store attached;
	// null otherwise -- for RAM, for the register half, and for an unbacked slot.
	//
	// This is the window's *memory mapping*, not its register dispatch: upstream
	// the whole half is ordinary guest memory at every width, so a `lbz`/`ldq`
	// inside it reads the store just like the 32-bit accessors do. Only the
	// register half is 32-bit-only (there is no `maybe_mmio` accessor at any other
	// width), which is why these are separate from `read_u32`/`write_u32`.
	const u8* window_cptr(u32 ea, u32 size = sizeof(u32)) const noexcept
	{
		return ls_at(ea, size);
	}

	u8* window_ptr(u32 ea, u32 size = sizeof(u32)) noexcept
	{
		return ls_at(ea, size);
	}

	// Resolves an address to the device that owns it. Returns null for RAM, for
	// an unmapped local store, and for a slot with nothing attached -- use
	// `classify` when the difference matters.
	//
	// `slot_offset` receives the offset within the 1 MiB slot, which is what a
	// device register index is derived from.
	MmioDevice* mmio_device_for(u32 ea, u32& slot_offset) const noexcept
	{
		if (ea < kRawSpuBase)
		{
			return nullptr;
		}
		const u32 rel = ea - kRawSpuBase;
		slot_offset = rel % kRawSpuOffset;
		// The local store is not register-mapped; see the note at the top of this
		// file. A 4-byte access at `slot_offset` ends at +3.
		if (slot_offset + sizeof(u32) - 1 < kSpuLsSize)
		{
			return nullptr;
		}
		return mmio(rel / kRawSpuOffset);
	}

	// Full decode, distinguishing the cases `mmio_device_for` collapses.
	AccessResult classify(u32 ea, u32 size = sizeof(u32)) const noexcept
	{
		if (ea < kRawSpuBase)
		{
			return valid(ea, size) ? AccessResult::ok : AccessResult::out_of_range;
		}
		const u32 rel = ea - kRawSpuBase;
		const u32 slot_offset = rel % kRawSpuOffset;
		if (slot_offset + size - 1 < kSpuLsSize)
		{
			return local_store(rel / kRawSpuOffset) != nullptr ? AccessResult::ok
			                                                   : AccessResult::unmapped_local_store;
		}
		// The window runs to the top of the 32-bit space, which decodes 512 slots.
		// Indexing `mmio_` with that directly would be out of bounds, so an
		// address in an unsupported slot is `no_device` like any other empty one
		// rather than undefined behaviour.
		return mmio(rel / kRawSpuOffset) == nullptr ? AccessResult::no_device
		                                            : AccessResult::ok;
	}

	// The MMIO-aware 32-bit accessors. These, and only these, correspond to the
	// reference's `__read_maybe_mmio32` / `__write_maybe_mmio32`; narrower and
	// wider accesses go straight to RAM, as they do upstream.
	//
	// `out` is left untouched on any failure, so a caller that ignores the result
	// reads a stale value rather than a zero that looks like hardware.
	AccessResult read_u32(u32 ea, u32& out) noexcept
	{
		u32 slot_offset = 0;
		if (MmioDevice* const device = mmio_device_for(ea, slot_offset))
		{
			if (!device->read_reg(ea, out))
			{
				return AccessResult::unknown_register;
			}
			return AccessResult::ok;
		}
		if (const u8* const ls = ls_at(ea, sizeof(u32)))
		{
			out = (u32{ls[0]} << 24) | (u32{ls[1]} << 16) | (u32{ls[2]} << 8) | u32{ls[3]};
			return AccessResult::ok;
		}
		const AccessResult where = classify(ea);
		if (where != AccessResult::ok)
		{
			return where;
		}
		const u8* const p = cptr(ea);
		out = (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
		return AccessResult::ok;
	}

	AccessResult write_u32(u32 ea, u32 value) noexcept
	{
		u32 slot_offset = 0;
		if (MmioDevice* const device = mmio_device_for(ea, slot_offset))
		{
			return device->write_reg(ea, value) ? AccessResult::ok
			                                    : AccessResult::unknown_register;
		}
		if (u8* const ls = ls_at(ea, sizeof(u32)))
		{
			ls[0] = static_cast<u8>(value >> 24);
			ls[1] = static_cast<u8>(value >> 16);
			ls[2] = static_cast<u8>(value >> 8);
			ls[3] = static_cast<u8>(value);
			return AccessResult::ok;
		}
		const AccessResult where = classify(ea);
		if (where != AccessResult::ok)
		{
			return where;
		}
		u8* const p = ptr(ea);
		p[0] = static_cast<u8>(value >> 24);
		p[1] = static_cast<u8>(value >> 16);
		p[2] = static_cast<u8>(value >> 8);
		p[3] = static_cast<u8>(value);
		return AccessResult::ok;
	}

private:
	// The backing pointer for an access of `size` bytes whose whole extent lies in
	// the slot's local-store half, or null for RAM, the register half, or a slot
	// with no attached store. Same extent test as `classify`/`mmio_device_for`, so
	// an access that straddles the `+kSpuLsSize` boundary into the register half is
	// a register access here too and never touches the store.
	u8* ls_at(u32 ea, u32 size) const noexcept
	{
		if (ea < kRawSpuBase)
		{
			return nullptr;
		}
		const u32 rel = ea - kRawSpuBase;
		const u32 slot_offset = rel % kRawSpuOffset;
		if (size == 0 || slot_offset + size - 1 >= kSpuLsSize)
		{
			return nullptr;
		}
		u8* const store = local_store(rel / kRawSpuOffset);
		return store != nullptr ? store + slot_offset : nullptr;
	}

	std::unique_ptr<u8[]> ram_;
	std::unique_ptr<u8[]> local_;
	struct Reservation
	{
		bool valid = false;
		u32 ea = 0;
		std::array<u8, 128> data{};
	};

	Reservation& reservation(u32 id) noexcept { return reservations_[static_cast<std::size_t>(id) % reservations_.size()]; }
	const Reservation& reservation(u32 id) const noexcept { return reservations_[static_cast<std::size_t>(id) % reservations_.size()]; }

	std::array<Reservation, 9> reservations_{};

	// Indexed by slot; a null entry means the slot is empty, which is what makes
	// `no_device` distinguishable from `unknown_register`.
	std::array<MmioDevice*, kMmioSlots> mmio_{};

	// Indexed by slot; a null entry means the local-store half of that slot has no
	// backing and reads as `unmapped_local_store`.
	std::array<u8*, kMmioSlots> ls_{};
};

} // namespace cellforge::memory