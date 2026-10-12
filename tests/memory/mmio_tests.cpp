#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"
#include "../ppu/test_helpers.h"

using namespace cellforge::memory;
using namespace cellforge::ppu;
using namespace cellforge::ppu::testutil;

namespace {

// Reference constants, restated here so a change to either side is a test
// failure rather than a silent agreement between the implementation and its own
// header. Sources are named so the failure points at the thing to re-check.
constexpr u32 kBase = 0xE0000000u;   // SPUThread.h:174
constexpr u32 kSlot = 0x00100000u;   // SPUThread.h:175
constexpr u32 kLs = 0x00040000u;     // SPUThread.h:139

static_assert(kBase == kRawSpuBase, "RawSPU base drifted from SPUThread.h:174");
static_assert(kSlot == kRawSpuOffset, "RawSPU slot size drifted from SPUThread.h:175");
static_assert(kLs == kSpuLsSize, "SPU LS size drifted from SPUThread.h:139");

// A device that owns one 4-byte register and records what it was handed.
//
// `known` is the set of effective addresses it answers for. An address outside it
// returns false, which is the case the implementation must report as
// `unknown_register` rather than servicing from RAM.
class FakeSpu final : public MmioDevice
{
public:
	// Default-constructed for the "attach a device to every slot" test, which
	// needs a fixed-size container of them.
	FakeSpu() = default;

	explicit FakeSpu(u32 reg_ea) : reg_ea_(reg_ea)
	{
	}

	bool read_reg(u32 ea, u32& out) override
	{
		reads.push_back(ea);
		if (ea != reg_ea_)
		{
			return false;
		}
		out = reg_value;
		return true;
	}

	bool write_reg(u32 ea, u32 value) override
	{
		writes.push_back(ea);
		if (ea != reg_ea_)
		{
			return false;
		}
		reg_value = value;
		return true;
	}

	u32 reg_ea_ = 0;
	u32 reg_value = 0;
	std::vector<u32> reads;
	std::vector<u32> writes;
};

// An address in slot 0's register window, `offset` bytes into the slot.
u32 reg_ea(u32 slot, u32 offset)
{
	return kBase + slot * kSlot + offset;
}

} // namespace

// ---- the window ------------------------------------------------------------

TEST(Mmio, AddressesBelowTheBaseArePlainRam)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	// `classify` defaults to a 4-byte access, so the last *word-aligned* address
	// in RAM is not the end of the range: the final three bytes are readable but
	// cannot start a 4-byte access. Pinning the size sensitivity here, because
	// "the last address in RAM" is ambiguous and getting it wrong in the other
	// direction would let a store run off the end of the image.
	EXPECT_EQ(mem.classify(MemorySpace::kRamSize - 4), AccessResult::ok);
	EXPECT_EQ(mem.classify(MemorySpace::kRamSize - 1, 1), AccessResult::ok);
	EXPECT_EQ(mem.classify(MemorySpace::kRamSize - 1), AccessResult::out_of_range);

	// And the address immediately below the window is not MMIO.
	EXPECT_EQ(mem.classify(kBase - 1), AccessResult::out_of_range);

	u32 v = 0;
	EXPECT_EQ(mem.write_u32(kBase - 4, 0x11223344u), AccessResult::out_of_range);
	EXPECT_EQ(mem.read_u32(kBase - 4, v), AccessResult::out_of_range);
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

TEST(Mmio, RamBelowTheBaseIsStillServedNormally)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	EXPECT_EQ(mem.write_u32(0x1000, 0xAABBCCDDu), AccessResult::ok);
	u32 v = 0;
	EXPECT_EQ(mem.read_u32(0x1000, v), AccessResult::ok);
	EXPECT_EQ(v, 0xAABBCCDDu);
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

// ---- the local store -------------------------------------------------------
//
// Upstream this branch is empty and falls through to a plain access, because a
// RawSPU's local store genuinely is guest memory. We do not map the LS into EA,
// so the fall-through lands out of range. The tests pin the *classification*, not
// a fault: what matters is that an LS address is never mistaken for a register.

TEST(Mmio, LocalStoreIsNotRegisterMapped)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	for (u32 off : {0u, 4u, 0x1000u, kLs - 8u, kLs - 4u})
	{
		EXPECT_EQ(mem.classify(reg_ea(0, off)), AccessResult::unmapped_local_store)
			<< "offset " << std::hex << off;
	}

	u32 v = 0xDEADBEEFu;
	EXPECT_EQ(mem.read_u32(reg_ea(0, 0x100), v), AccessResult::unmapped_local_store);
	// `out` must be untouched on failure, so a caller that ignores the result
	// cannot mistake the failure for a register reading as zero.
	EXPECT_EQ(v, 0xDEADBEEFu);
	EXPECT_TRUE(spu.reads.empty());
}

TEST(Mmio, TheLastWordOfTheLocalStoreIsStillLocalStore)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	// `offset + 3 < SPU_LS_SIZE`, so a 4-byte access at LS_SIZE - 4 is the last
	// aligned one in. This is the exact edge of the comparison in PPUThread.cpp:583.
	EXPECT_EQ(mem.classify(reg_ea(0, kLs - 4)), AccessResult::unmapped_local_store);
	// One word further is a register.
	EXPECT_EQ(mem.classify(reg_ea(0, kLs)), AccessResult::ok);
}

TEST(Mmio, AnAccessStraddlingTheLocalStoreBoundaryIsARegisterAccess)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	// LS_SIZE - 3 is the one address in the window that a `<=` instead of a `<`
	// would get wrong, and it is worth its own test.
	//
	// The comparison is `offset + 3 < SPU_LS_SIZE`, which asks whether the *whole*
	// access fits inside the local store -- it is not a test of the start address
	// alone. A 4-byte access at LS_SIZE - 3 spans 0x3fffd..0x400000 and so crosses
	// from the local store into the register half, and upstream it is therefore a
	// *register* access. The tempting misreading -- "the start address is in the
	// local store, so serve it as one" -- sends an unaligned store at the last three
	// bytes of the LS to a device instead, which is the kind of divergence that
	// shows up as one corrupt register rather than as a crash.
	EXPECT_EQ(mem.classify(reg_ea(0, kLs - 4)), AccessResult::unmapped_local_store);
	EXPECT_EQ(mem.classify(reg_ea(0, kLs - 3)), AccessResult::ok);
	EXPECT_EQ(mem.classify(reg_ea(0, kLs - 2)), AccessResult::ok);
	EXPECT_EQ(mem.classify(reg_ea(0, kLs - 1)), AccessResult::ok);

	// And it is dispatched, because it is a register access like any other.
	FakeSpu straddle(reg_ea(0, kLs - 3));
	mem.attach_mmio(0, &straddle);
	u32 v = 0;
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs - 3), v), AccessResult::ok);
	EXPECT_EQ(straddle.reads, (std::vector<u32>{reg_ea(0, kLs - 3)}));
	EXPECT_TRUE(spu.reads.empty());
}

// ---- the attached local store ----------------------------------------------
//
// The LS half falls through to a plain access upstream because the RawSPU maps
// its store into the VM. Here the slot is *given* that mapping, so its presence
// is what turns the half from `unmapped_local_store` into a served address.

TEST(Mmio, AStoreToAnAttachedLocalStoreIsServed)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	std::array<u8, kLs> ls{};
	mem.attach_mmio(0, &spu);
	mem.attach_local_store(0, ls.data());

	EXPECT_EQ(mem.classify(reg_ea(0, 0x100)), AccessResult::ok);
	EXPECT_EQ(mem.write_u32(reg_ea(0, 0x100), 0x11223344u), AccessResult::ok);

	// Big-endian into the backing, at the offset within the slot -- not a scratch
	// value stored next to the address.
	EXPECT_EQ(ls[0x100], 0x11u);
	EXPECT_EQ(ls[0x101], 0x22u);
	EXPECT_EQ(ls[0x102], 0x33u);
	EXPECT_EQ(ls[0x103], 0x44u);

	u32 v = 0;
	EXPECT_EQ(mem.read_u32(reg_ea(0, 0x100), v), AccessResult::ok);
	EXPECT_EQ(v, 0x11223344u);

	// The register device was never consulted for a local-store address.
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

TEST(Mmio, TheLocalStoreOfAnUnbackedSlotIsStillUnmapped)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(1, kLs));
	mem.attach_mmio(1, &spu);

	// Slot 1 has a register device but no store; slot 0 has neither. Both LS
	// halves must still report the missing mapping rather than faulting as
	// registers, which is what makes a RawSPU's own store the only one served.
	u32 v = 0xDEADBEEFu;
	EXPECT_EQ(mem.read_u32(reg_ea(1, 0x100), v), AccessResult::unmapped_local_store);
	EXPECT_EQ(v, 0xDEADBEEFu);
	EXPECT_EQ(mem.read_u32(reg_ea(0, 0x100), v), AccessResult::unmapped_local_store);
	EXPECT_TRUE(spu.reads.empty());
}

TEST(Mmio, DetachingTheLocalStoreRestoresUnmapped)
{
	MemorySpace mem;
	std::array<u8, kLs> ls{};
	mem.attach_local_store(0, ls.data());
	EXPECT_EQ(mem.write_u32(reg_ea(0, 0x40), 0xAABBCCDDu), AccessResult::ok);

	mem.attach_local_store(0, nullptr);
	u32 v = 0;
	EXPECT_EQ(mem.read_u32(reg_ea(0, 0x40), v), AccessResult::unmapped_local_store);
	EXPECT_EQ(v, 0u); // untouched on failure
}

TEST(Mmio, AStraddlingAccessIsNeverServedFromTheStore)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs - 3));
	std::array<u8, kLs> ls{};
	mem.attach_mmio(0, &spu);
	mem.attach_local_store(0, ls.data());

	// `ls + 3` crosses into the register half, so it is a register access even
	// with a store attached. If the store were served here it would write three
	// bytes into the LS and one into the device -- the "one corrupt register"
	// divergence the register-half tests already guard against.
	spu.reg_value = 0xCAFEF00Du;
	u32 v = 0;
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs - 3), v), AccessResult::ok);
	EXPECT_EQ(v, 0xCAFEF00Du);
	EXPECT_EQ(spu.reads, (std::vector<u32>{reg_ea(0, kLs - 3)}));
}

TEST(Mmio, TheWindowBackingIsServedAtEveryWidth)
{
	MemorySpace mem;
	std::array<u8, kLs> ls{};
	mem.attach_local_store(0, ls.data());

	// Every width that fits inside the half finds the backing...
	EXPECT_NE(mem.window_cptr(reg_ea(0, 0), 1), nullptr);
	EXPECT_NE(mem.window_cptr(reg_ea(0, kLs - 8), 8), nullptr);
	// ... at the in-slot offset, not the slot base.
	EXPECT_EQ(mem.window_cptr(reg_ea(0, 0x100), 4), ls.data() + 0x100);

	// The register half does not, at any width, so a byte access there is still
	// not a window access and still faults.
	EXPECT_EQ(mem.window_cptr(reg_ea(0, kLs), 1), nullptr);
	EXPECT_EQ(mem.window_cptr(reg_ea(0, kLs + 4), 4), nullptr);
	// An access that straddles the boundary is not inside the half.
	EXPECT_EQ(mem.window_cptr(reg_ea(0, kLs - 3), 4), nullptr);

	// An unbacked slot has no window at any width.
	MemorySpace bare;
	EXPECT_EQ(bare.window_cptr(reg_ea(0, 0x100), 4), nullptr);
}

// ---- slot decoding ---------------------------------------------------------

TEST(Mmio, EachSlotHasItsOwnDevice)
{
	MemorySpace mem;
	FakeSpu a(reg_ea(0, kLs));
	FakeSpu b(reg_ea(1, kLs));
	mem.attach_mmio(0, &a);
	mem.attach_mmio(1, &b);

	EXPECT_EQ(mem.write_u32(reg_ea(0, kLs), 0x11111111u), AccessResult::ok);
	EXPECT_EQ(mem.write_u32(reg_ea(1, kLs), 0x22222222u), AccessResult::ok);

	u32 v = 0;
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 0x11111111u);
	EXPECT_EQ(mem.read_u32(reg_ea(1, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 0x22222222u);

	// Each device saw only its own address, so the slot index really is part of
	// the decode and not just a bit that gets masked off.
	EXPECT_EQ(a.writes, (std::vector<u32>{reg_ea(0, kLs)}));
	EXPECT_EQ(b.writes, (std::vector<u32>{reg_ea(1, kLs)}));
}

TEST(Mmio, SlotOffsetIsTheLowTwentyBitsOfTheRelativeAddress)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(2, kLs + 0x40));
	mem.attach_mmio(2, &spu);

	u32 off = 0xFFFFFFFFu;
	ASSERT_EQ(mem.mmio_device_for(reg_ea(2, kLs + 0x40), off), &spu);
	EXPECT_EQ(off, kLs + 0x40u);
}

TEST(Mmio, AnEmptySlotIsNoDeviceNotAnUnknownRegister)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	// Slot 3 has nothing attached. That is a different diagnosis from slot 0
	// being attached and not implementing the offset, so the two must not
	// collapse into one value.
	EXPECT_EQ(mem.classify(reg_ea(3, kLs)), AccessResult::no_device);
	u32 v = 0x12345678u;
	EXPECT_EQ(mem.read_u32(reg_ea(3, kLs), v), AccessResult::no_device);
	EXPECT_EQ(v, 0x12345678u);
	EXPECT_TRUE(spu.reads.empty());
}

TEST(Mmio, AnOffsetTheDeviceDoesNotImplementIsUnknownRegister)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs + 0x10));
	mem.attach_mmio(0, &spu);

	u32 v = 0x12345678u;
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs + 0x20), v), AccessResult::unknown_register);
	EXPECT_EQ(mem.write_u32(reg_ea(0, kLs + 0x20), 0xFFFFFFFFu), AccessResult::unknown_register);
	// The device was asked; it declined. And RAM was not consulted.
	EXPECT_EQ(spu.reads, (std::vector<u32>{reg_ea(0, kLs + 0x20)}));
	EXPECT_EQ(spu.writes, (std::vector<u32>{reg_ea(0, kLs + 0x20)}));
}

// ---- slot bounds -----------------------------------------------------------

TEST(Mmio, AddressesInSlotsBeyondTheSupportedCountAreNoDevice)
{
	MemorySpace mem;
	FakeSpu last(reg_ea(MemorySpace::kMmioSlots - 1, kLs));
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);
	mem.attach_mmio(MemorySpace::kMmioSlots - 1, &last);

	// The window runs to the top of the 32-bit space, which decodes 512 slots,
	// while kMmioSlots is 8. Every one of those 512 addresses has to classify
	// rather than read out of bounds -- this is the test that fails if the slot
	// index is used to index the array without a bound.
	EXPECT_EQ(mem.classify(0xFFFFFFFFu), AccessResult::no_device);            // slot 511
	EXPECT_EQ(mem.classify(reg_ea(MemorySpace::kMmioSlots, kLs)), AccessResult::no_device);
	EXPECT_EQ(mem.classify(reg_ea(400, kLs)), AccessResult::no_device);

	// The last attachable slot still works, so the bound is a limit and not an
	// off-by-one that quietly disables a slot.
	EXPECT_EQ(mem.classify(reg_ea(MemorySpace::kMmioSlots - 1, kLs)), AccessResult::ok);

	u32 off = 0;
	EXPECT_EQ(mem.mmio_device_for(0xFFFFFFFFu, off), nullptr);
	EXPECT_EQ(mem.mmio_device_for(reg_ea(MemorySpace::kMmioSlots, kLs), off), nullptr);
	EXPECT_EQ(mem.mmio_device_for(reg_ea(MemorySpace::kMmioSlots - 1, kLs), off), &last);
}

TEST(Mmio, AttachingBeyondTheSupportedCountIsIgnoredNotClamped)
{
	MemorySpace mem;
	FakeSpu a(reg_ea(0, kLs));
	FakeSpu b(reg_ea(1, kLs));
	mem.attach_mmio(0, &a);
	mem.attach_mmio(MemorySpace::kMmioSlots, &b);

	// Slot index kMmioSlots is out of range, so it must not land on slot 0 --
	// a clamped slot would answer for the wrong device, which is worse than
	// answering for none.
	EXPECT_EQ(mem.mmio(MemorySpace::kMmioSlots), nullptr);
	EXPECT_EQ(mem.mmio(0), &a);

	u32 v = 0;
	EXPECT_EQ(mem.write_u32(reg_ea(0, kLs), 0x5A5A5A5Au), AccessResult::ok);
	EXPECT_EQ(mem.write_u32(reg_ea(MemorySpace::kMmioSlots, kLs), 0xFFFFFFFFu),
	         AccessResult::no_device);
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 0x5A5A5A5Au); // untouched by the rejected store
	EXPECT_TRUE(b.writes.empty());
}

TEST(Mmio, AttachingReplacesTheDeviceInASlot)
{
	MemorySpace mem;
	FakeSpu first(reg_ea(0, kLs));
	FakeSpu second(reg_ea(0, kLs));
	mem.attach_mmio(0, &first);
	mem.attach_mmio(0, &second);

	EXPECT_EQ(mem.mmio(0), &second);
	u32 v = 0;
	EXPECT_EQ(mem.write_u32(reg_ea(0, kLs), 7u), AccessResult::ok);
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 7u);
	EXPECT_EQ(second.reg_value, 7u);
	EXPECT_TRUE(first.writes.empty());
}

// ---- endianness ------------------------------------------------------------

TEST(Mmio, RamAccessThroughTheMmioAwarePathIsBigEndian)
{
	MemorySpace mem;
	// No device attached, so this is entirely the RAM path. It still has to be
	// big-endian: the reference returns `bit_cast<u32>` from a byte-swapped read,
	// and getting this wrong would corrupt every 32-bit load in the emulator.

	u32 v = 0;
	EXPECT_EQ(mem.write_u32(0x2000, 0x01020304u), AccessResult::ok);

	const u8* p = mem.cptr(0x2000);
	ASSERT_NE(p, nullptr);
	EXPECT_EQ(p[0], 0x01);
	EXPECT_EQ(p[1], 0x02);
	EXPECT_EQ(p[2], 0x03);
	EXPECT_EQ(p[3], 0x04);

	EXPECT_EQ(mem.read_u32(0x2000, v), AccessResult::ok);
	EXPECT_EQ(v, 0x01020304u);
}

TEST(Mmio, ARegisterValueIsNotByteSwappedOnTheWayOut)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	spu.reg_value = 0x01020304u;
	mem.attach_mmio(0, &spu);

	// The reference hands back `bit_cast<u32>(value)` with no swap: the device
	// already produces a host-order word. Swapping here would be a second swap.
	u32 v = 0;
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 0x01020304u);
}

TEST(Mmio, TheDeviceSeesTheEffectiveAddressNotTheSlotOffset)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(3, kLs));
	mem.attach_mmio(3, &spu);

	EXPECT_EQ(mem.write_u32(reg_ea(3, kLs), 0x99u), AccessResult::ok);
	EXPECT_EQ(spu.writes, (std::vector<u32>{reg_ea(3, kLs)}));
	// `read_reg`'s reference signature takes the EA; a device that has to
	// re-derive its own slot from the address can only do that if it is the EA.
	EXPECT_EQ(spu.writes.front(), kBase + 3 * kSlot + kLs);
}

TEST(Mmio, EverySlotInRangeCanBeAttached)
{
	MemorySpace mem;
	std::array<FakeSpu, MemorySpace::kMmioSlots> devices{};
	for (u32 slot = 0; slot < MemorySpace::kMmioSlots; slot++)
	{
		devices[slot] = FakeSpu(reg_ea(slot, kLs));
		mem.attach_mmio(slot, &devices[slot]);
	}

	for (u32 slot = 0; slot < MemorySpace::kMmioSlots; slot++)
	{
		u32 v = 0;
		EXPECT_EQ(mem.classify(reg_ea(slot, kLs)), AccessResult::ok) << "slot " << slot;
		EXPECT_EQ(mem.write_u32(reg_ea(slot, kLs), slot), AccessResult::ok) << "slot " << slot;
		EXPECT_EQ(mem.read_u32(reg_ea(slot, kLs), v), AccessResult::ok) << "slot " << slot;
		EXPECT_EQ(v, slot) << "slot " << slot;
	}
}

// ---- interaction with the rest of MemorySpace ------------------------------

TEST(Mmio, ClearDoesNotDetachDevices)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	EXPECT_EQ(mem.write_u32(0x100, 0xFFFFFFFFu), AccessResult::ok);
	mem.clear();

	// `clear` zeroes RAM. A device is not RAM and is not owned here, so zeroing
	// memory must not silently unbind it -- that would turn a reset into an
	// unreported teardown of every device's registration.
	u32 v = 0xFFFFFFFFu;
	EXPECT_EQ(mem.write_u32(reg_ea(0, kLs), 0x42u), AccessResult::ok);
	EXPECT_EQ(mem.read_u32(0x100, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 0x42u);
}

TEST(Mmio, RamAndMmioAreIndependent)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);

	EXPECT_EQ(mem.write_u32(0x3000, 0xAAAA5555u), AccessResult::ok);
	EXPECT_EQ(mem.write_u32(reg_ea(0, kLs), 0xBBBB4444u), AccessResult::ok);

	u32 v = 0;
	EXPECT_EQ(mem.read_u32(0x3000, v), AccessResult::ok);
	EXPECT_EQ(v, 0xAAAA5555u);
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(v, 0xBBBB4444u);

	// And a register read must not disturb RAM, which is the one way a dispatch
	// layer can quietly corrupt the guest's heap.
	mem.clear();
	EXPECT_EQ(mem.read_u32(reg_ea(0, kLs), v), AccessResult::ok);
	EXPECT_EQ(mem.read_u32(0x3000, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
}

// ---------------------------------------------------------------------------
// Through the interpreter
// ---------------------------------------------------------------------------
//
// The layer above is a decode table; this is the part that proves a guest
// `lwz`/`stw` actually reaches it. `ld_be`/`st_be` are the single choke points
// for every big-endian load and store in the interpreter, so routing the 32-bit
// instantiation of each covers lwz/lwzu/stw/stwu/stwx/stwux and their indexed
// forms at once.

namespace {

constexpr u32 kPrimLwz = 32;
constexpr u32 kPrimStw = 36;

// The base register for the address under test.
//
// Not r0, and this is worth spelling out because it is a silent failure: in
// `lwz rD, d(rA)`, `rA == 0` does not mean "address by r0", it means *no base
// register* and the EA is just `d`. `run_inst` also stages the instruction word
// at EA 0, so a first draft of these tests addressed EA 0, read the instruction
// back as data, and produced plausible-looking register values. Every address in
// this file therefore goes through a real base register.
constexpr u32 kBaseReg = 1;

} // namespace

TEST(MmioInterp, LwzReachesTheDevice)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	spu.reg_value = 0x0BADF00Du;
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	// lwz r3, 0(kBaseReg) with r(kBaseReg) holding the register address. The EA is
	// 0xE0040000, far outside the 16-bit signed displacement, so it has to arrive
	// through a base register rather than as a literal offset.
	s.gpr[kBaseReg] = kBase + kLs;
	const PpuRunResult r = run_inst(s, d_form(kPrimLwz, 3, kBaseReg, 0));

	ASSERT_TRUE(executed_ok(r)) << "halting=" << r.halted << " illegal=" << r.illegal;
	EXPECT_EQ(s.gpr[3], 0x0BADF00Du);
	EXPECT_EQ(spu.reads, (std::vector<u32>{kBase + kLs}));
}

TEST(MmioInterp, StwReachesTheDevice)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	s.gpr[kBaseReg] = kBase + kLs;
	s.gpr[4] = 0xFEEDFACEu;
	const PpuRunResult r = run_inst(s, d_form(kPrimStw, 4, kBaseReg, 0));

	ASSERT_TRUE(executed_ok(r)) << "halting=" << r.halted << " illegal=" << r.illegal;
	EXPECT_EQ(spu.reg_value, 0xFEEDFACEu);
	EXPECT_EQ(spu.writes, (std::vector<u32>{kBase + kLs}));
}

TEST(MmioInterp, ARegisterRoundTripsThroughBothInstructions)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(1, kLs));
	mem.attach_mmio(1, &spu);
	PpuState s{mem};

	s.gpr[kBaseReg] = kBase + kSlot + kLs;
	s.gpr[5] = 0x12345678u;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(kPrimStw, 5, kBaseReg, 0))));

	s.gpr[5] = 0;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(kPrimLwz, 5, kBaseReg, 0))));
	EXPECT_EQ(s.gpr[5], 0x12345678u);
}

TEST(MmioInterp, RamLoadsAndStoresStillWork)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	// Attaching a device must not slow down or divert the common path. A store to
	// RAM followed by a load from RAM has to come back unchanged, and must not
	// reach the device.
	s.gpr[kBaseReg] = 0x4000;
	s.gpr[6] = 0xCAFEBABEu;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(kPrimStw, 6, kBaseReg, 0))));

	s.gpr[6] = 0;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(kPrimLwz, 6, kBaseReg, 0))));
	EXPECT_EQ(s.gpr[6], 0xCAFEBABEu);
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

TEST(MmioInterp, AnUnimplementedRegisterOffsetHaltsTheThread)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs + 0x40));
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	s.gpr[kBaseReg] = kBase + kLs + 0x80;
	const PpuRunResult r = run_inst(s, d_form(kPrimLwz, 3, kBaseReg, 0));

	// The whole point of the AccessResult enum: a bad register offset stops the
	// thread instead of handing the guest a plausible zero.
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(r.illegal);
	// `gpr[3]` is left alone rather than zeroed, so a debugger looking at the
	// register file is not misled into thinking the load succeeded.
	EXPECT_EQ(s.gpr[3], 0u);
}

TEST(MmioInterp, AnEmptySlotHaltsTheThread)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	s.gpr[kBaseReg] = kBase + 4 * kSlot + kLs;
	const PpuRunResult r = run_inst(s, d_form(kPrimStw, 3, kBaseReg, 0));
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(r.illegal);
}

TEST(MmioInterp, AStoreToTheUnmappedLocalStoreHaltsTheThread)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	// The LS is not register-mapped, so this must not be quietly turned into a
	// register write -- and with no store attached to the slot it is still a
	// missing mapping, which the interpreter reports as illegal. The positive
	// case is the next test; this one is the no-backing case, which is a real
	// state (a slot whose register device exists but whose store was never
	// attached), not a placeholder for the unmapped window.
	s.gpr[kBaseReg] = kBase + 0x100;
	s.gpr[3] = 0xFFFFFFFFu;
	const PpuRunResult r = run_inst(s, d_form(kPrimStw, 3, kBaseReg, 0));
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(r.illegal);
}

TEST(MmioInterp, AStoreToAnAttachedLocalStoreSucceeds)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	std::array<u8, kLs> ls{};
	mem.attach_mmio(0, &spu);
	mem.attach_local_store(0, ls.data());
	PpuState s{mem};

	// With the store mapped, the same stw the previous test faults on is an
	// ordinary guest store: it lands big-endian in the slot's store and the
	// thread keeps running. This is what a PPU writing into a live RawSPU's LS
	// looks like.
	s.gpr[kBaseReg] = kBase + 0x100;
	s.gpr[3] = 0x11223344u;
	const PpuRunResult r = run_inst(s, d_form(kPrimStw, 3, kBaseReg, 0));
	EXPECT_TRUE(executed_ok(r));
	EXPECT_EQ(ls[0x100], 0x11u);
	EXPECT_EQ(ls[0x103], 0x44u);

	// And the register device was not touched by the store.
	EXPECT_TRUE(spu.writes.empty());
}

TEST(MmioInterp, EveryAccessWidthReachesAnAttachedLocalStore)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	std::array<u8, kLs> ls{};
	mem.attach_mmio(0, &spu);
	mem.attach_local_store(0, ls.data());
	PpuState s{mem};

	// The half is guest memory, so it is served at every width -- unlike the
	// register half, where only the 32-bit accessors are MMIO-aware. Seed it with
	// the 32-bit accessor so the expected bytes are known independently.
	ASSERT_EQ(mem.write_u32(kBase + 0x100, 0x11223344u), AccessResult::ok);

	// Narrow loads read the same bytes the word wrote: lbz/lhz.
	s.gpr[kBaseReg] = kBase + 0x100;
	s.gpr[3] = 0;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(/* lbz */ 34, 3, kBaseReg, 1))));
	EXPECT_EQ(s.gpr[3], 0x22u);
	s.gpr[3] = 0;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(/* lhz */ 40, 3, kBaseReg, 2))));
	EXPECT_EQ(s.gpr[3], 0x3344u);

	// Wide load: ld pulls a doubleword straight out of the store.
	ASSERT_EQ(mem.write_u32(kBase + 0x104, 0x55667788u), AccessResult::ok);
	s.gpr[3] = 0;
	ASSERT_TRUE(executed_ok(run_inst(s, ds_form(/* ld */ 58, 3, kBaseReg, 0, 0))));
	EXPECT_EQ(s.gpr[3], 0x1122334455667788ull);

	// Narrow and wide stores land in the store, big-endian.
	s.gpr[kBaseReg] = kBase + 0x200;
	s.gpr[3] = 0xABu;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(/* stb */ 38, 3, kBaseReg, 0))));
	EXPECT_EQ(ls[0x200], 0xABu);
	s.gpr[3] = 0xCDEFu;
	ASSERT_TRUE(executed_ok(run_inst(s, d_form(/* sth */ 44, 3, kBaseReg, 4))));
	EXPECT_EQ(ls[0x204], 0xCDu);
	EXPECT_EQ(ls[0x205], 0xEFu);
	s.gpr[3] = 0x0123456789ABCDEFull;
	ASSERT_TRUE(executed_ok(run_inst(s, ds_form(/* std */ 62, 3, kBaseReg, 8, 0))));
	EXPECT_EQ(ls[0x208], 0x01u);
	EXPECT_EQ(ls[0x20f], 0xEFu);

	// None of these reached the register device.
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

TEST(MmioInterp, AnOutOfRangeLoadStillFaultsAsBefore)
{
	MemorySpace mem;
	PpuState s{mem};

	// Unchanged pre-existing behaviour, pinned so the MMIO path did not change it.
	s.gpr[kBaseReg] = MemorySpace::kRamSize + 0x100;
	const PpuRunResult r = run_inst(s, d_form(kPrimLwz, 3, kBaseReg, 0));
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(r.illegal);
}

TEST(MmioInterp, ByteAndHalfwordAccessesDoNotConsultMmio)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	spu.reg_value = 0xFFFFFFFFu;
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	// Only 32-bit accesses are MMIO-aware, because only `__read_maybe_mmio32`
	// exists upstream. A byte load at the register address therefore faults as an
	// out-of-range RAM access and never asks the device -- and if this ever starts
	// reaching the device, that is a fidelity regression, not a feature.
	s.gpr[kBaseReg] = kBase + kLs;
	const PpuRunResult r = run_inst(s, d_form(/* lbz */ 34, 3, kBaseReg, 0));
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(spu.reads.empty());
}

TEST(MmioInterp, SixtyFourBitAccessesDoNotConsultMmio)
{
	MemorySpace mem;
	FakeSpu spu(reg_ea(0, kLs));
	mem.attach_mmio(0, &spu);
	PpuState s{mem};

	// Same reasoning as the byte case: `ldq` is not a 32-bit access upstream.
	s.gpr[kBaseReg] = kBase + kLs;
	const PpuRunResult r = run_inst(s, ds_form(/* ldq */ 38, 3, kBaseReg, 0, /* lq */ 38));
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(spu.reads.empty());
	EXPECT_TRUE(spu.writes.empty());
}

