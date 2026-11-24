#include <cstdint>
#include <cstring>

#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"
#include "../../src/spu/interpreter.h"
#include "../../src/spu/mfc.h"
#include "../../src/spu/mmio.h"
#include "../../src/spu/state.h"

using namespace cellforge;
using namespace cellforge::spu;
using cellforge::memory::AccessResult;
using cellforge::memory::MemorySpace;

namespace {

// Reference constants restated so a drift on either side is a failure rather
// than a silent agreement.
constexpr std::uint32_t kBase = 0xE0000000u;   // SPUThread.h:174
constexpr std::uint32_t kSlot = 0x00100000u;   // SPUThread.h:175
constexpr std::uint32_t kLs = 0x00040000u;     // SPUThread.h:139
constexpr std::uint32_t kProb = 0x00040000u;   // SPUThread.h:177

static_assert(kBase == memory::kRawSpuBase);
static_assert(kSlot == memory::kRawSpuOffset);
static_assert(kLs == memory::kSpuLsSize);

// A device attached to slot 0 of a real MemorySpace, so the tests go through the
// dispatch layer rather than calling the device directly. Going direct would skip
// the offset arithmetic this is actually about.
struct Fixture
{
	SpuState state;
	SpuControlRegisters device{state, 0};
	MemorySpace mem;

	Fixture()
	{
		mem.attach_mmio(0, &device);
		// The proxy transfers move data, so the SPU needs the same memory the
		// dispatch layer is attached to. Without this `spu_dma_transfer` faults on the
		// missing pointer and every transfer test would pass while asserting nothing
		// about the transfer.
		state.attach_memory(&mem);
	}

	std::uint32_t ea(std::uint32_t offset) const
	{
		// Registers begin `kProb` into the slot, not at the slot base. The first
		// draft of this fixture returned `kBase + offset`, which put every access in
		// the local store -- and since the local store is reported rather than
		// served, all 37 tests failed at once with `unmapped_local_store`. The
		// offsets in `reg::` are offsets from the *register block*, so the two
		// constants have to be added separately.
		return kBase + kProb + offset;
	}

	// Reads through `MemorySpace`, so a failure is visible as an AccessResult
	// rather than as a bool the device returned.
	AccessResult read(std::uint32_t offset, std::uint32_t& out)
	{
		return mem.read_u32(ea(offset), out);
	}

	AccessResult write(std::uint32_t offset, std::uint32_t value)
	{
		return mem.write_u32(ea(offset), value);
	}

	// Writes all five command fields, which is the precondition for a commit.
	void arm_command(std::uint32_t cmd, std::uint32_t size = 4, std::uint32_t tag = 1,
	                 std::uint32_t lsa = 0, std::uint32_t eal = 0x1000)
	{
		EXPECT_EQ(write(reg::kMfcLsa, lsa), AccessResult::ok);
		EXPECT_EQ(write(reg::kMfcEah, 0), AccessResult::ok);
		EXPECT_EQ(write(reg::kMfcEal, eal), AccessResult::ok);
		EXPECT_EQ(write(reg::kMfcSizeTag, (size << 16) | tag), AccessResult::ok);
		EXPECT_EQ(write(reg::kMfcClassCmd, cmd), AccessResult::ok);
	}
};

} // namespace

// ---------------------------------------------------------------------------
// Address decode
// ---------------------------------------------------------------------------

TEST(SpuMmio, RegistersStartAfterTheLocalStore)
{
	Fixture f;

	// `kMfcLsa` is 0x3004 *within the register block*, which begins 0x40000 into
	// the slot. If `offset_of` forgot `RAW_SPU_PROB_OFFSET` this would land in the
	// local store and the read below would be `unmapped_local_store`.
	std::uint32_t v = 0;
	EXPECT_EQ(f.read(reg::kMfcQStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x80000008u);
}

TEST(SpuMmio, TheFirstSlotOffsetIsProbOffsetPlusRegister)
{
	Fixture f;
	std::uint32_t offset = 0;
	ASSERT_TRUE(f.device.offset_of(kBase + kProb + reg::kMfcLsa, offset));
	EXPECT_EQ(offset, reg::kMfcLsa);
}

TEST(SpuMmio, EaOfIsTheInverseOfOffsetOf)
{
	Fixture f;

	const std::uint32_t offsets[] = {reg::kMfcLsa, reg::kSpuRdSigNotify1,
	                                 reg::kSpuRdSigNotify2};
	for (std::uint32_t offset : offsets)
	{
		std::uint32_t decoded = 0;
		ASSERT_TRUE(f.device.offset_of(f.device.ea_of(offset), decoded));
		EXPECT_EQ(decoded, offset);
	}
}

TEST(SpuMmio, ALocalStoreAddressIsNotARegister)
{
	Fixture f;

	// The local store occupies the first 0x40000 of the slot. Unmasked, an address
	// there would alias onto a small register offset and answer with a register,
	// which is the specific bug `RAW_SPU_PROB_OFFSET` exists to prevent.
	std::uint32_t offset = 0xFFFFFFFFu;
	EXPECT_FALSE(f.device.offset_of(kBase + 0x0000, offset));
	EXPECT_FALSE(f.device.offset_of(kBase + kProb - 4, offset));

	// Through the dispatch layer the local store is reported as such, not as an
	// unknown register: the two mean different things.
	std::uint32_t v = 0;
	EXPECT_EQ(f.mem.read_u32(kBase + 0x0000, v), AccessResult::unmapped_local_store);
	EXPECT_EQ(f.mem.read_u32(kBase + kProb - 4, v), AccessResult::unmapped_local_store);

	// The first address past the local store is a register offset of zero, which is
	// not a register -- so it is `unknown_register`. The transition between the two
	// verdicts is exactly at `kProb`.
	EXPECT_EQ(f.mem.read_u32(kBase + kProb, v), AccessResult::unknown_register);
}

TEST(SpuMmio, AnAddressInAnotherSlotIsNotARegister)
{
	SpuState state;
	SpuControlRegisters device{state, 0};
	std::uint32_t offset = 0;

	// Below the slot, and below the window, are rejected outright.
	EXPECT_FALSE(device.offset_of(kBase + kProb - 4, offset));
	EXPECT_FALSE(device.offset_of(kProb - 4, offset));

	// Slot 1's registers belong to a different SPU. Rejecting them here reaches the
	// same verdict the reference reaches by letting the offset run large and fall
	// out of its switch, without the wrap.
	EXPECT_FALSE(device.offset_of(kBase + kSlot + kProb + reg::kMfcLsa, offset));
	EXPECT_FALSE(device.offset_of(kBase + kSlot * 2 + kProb + reg::kSpuNpc, offset));
	EXPECT_FALSE(device.offset_of(0xFFFFFFFFu, offset));

	// `MemorySpace` never offers a cross-slot address in the first place, since it
	// resolves the slot from the address before choosing a device -- so this bound is
	// a second line of defence rather than the only one.
}

TEST(SpuMmio, EveryRegisterOffsetLandsInsideItsOwnSlot)
{
	// The invariant that makes the slot bound in `offset_of` safe. Offsets are
	// measured from `RAW_SPU_PROB_OFFSET`, so the address a register lives at is
	// `kProb + offset` within the slot -- and that has to stay under the 1 MiB slot
	// size for every register, including the two whose offsets alone look too big.
	constexpr std::uint32_t offsets[] = {
	    reg::kMfcLsa,        reg::kMfcEah,        reg::kMfcEal,
	    reg::kMfcSizeTag,    reg::kMfcClassCmd,   reg::kMfcQStatus,
	    reg::kPrxyQueryType, reg::kPrxyQueryMask, reg::kPrxyTagStatus,
	    reg::kSpuOutMbox,    reg::kSpuInMbox,     reg::kSpuMboxStatus,
	    reg::kSpuRunCntl,    reg::kSpuStatus,     reg::kSpuNpc,
	    reg::kSpuRdSigNotify1, reg::kSpuRdSigNotify2,
	};

	for (std::uint32_t offset : offsets)
	{
		EXPECT_LT(kProb + offset, kSlot)
			<< "offset 0x" << std::hex << offset << " lands outside its slot";
	}

	// And the two that caused the confusion, spelled out. Both sums are inside the
	// 1 MiB slot, which is the whole point.
	EXPECT_EQ(kProb + reg::kSpuRdSigNotify1, 0x5400Cu);
	EXPECT_EQ(kProb + reg::kSpuRdSigNotify2, 0x5C00Cu);
}

TEST(SpuMmio, HigherSlotsDecode)
{
	SpuState state;
	SpuControlRegisters device{state, 3};
	MemorySpace mem;
	mem.attach_mmio(3, &device);

	std::uint32_t v = 0;
	EXPECT_EQ(mem.write_u32(kBase + 3 * kSlot + kProb + reg::kSpuRunCntl, 1),
	          AccessResult::ok);
	EXPECT_EQ(mem.read_u32(kBase + 3 * kSlot + kProb + reg::kSpuRunCntl, v),
	          AccessResult::ok);
	EXPECT_EQ(v, 1u);
	// Slot 3's device must not answer for slot 0's address.
	EXPECT_EQ(mem.read_u32(kBase + kProb + reg::kSpuRunCntl, v), AccessResult::no_device);
}

TEST(SpuMmio, AnUnimplementedOffsetIsUnknownRegister)
{
	Fixture f;

	// 0x3060 is in the register window but is not a register. This has to be an
	// error rather than a zero: the reference throws
	// "Invalid RawSPU MMIO offset" in the same situation.
	std::uint32_t v = 0xDEADBEEFu;
	EXPECT_EQ(f.read(0x3060, v), AccessResult::unknown_register);
	EXPECT_EQ(v, 0xDEADBEEFu); // output word untouched on failure
	EXPECT_EQ(f.write(0x3060, 0), AccessResult::unknown_register);
}

TEST(SpuMmio, ARegisterWithNoReadSideIsUnknownOnRead)
{
	Fixture f;

	// `kMfcLsa` is write-only: the reference's read switch has no arm for 0x3004, so
	// reading it is an illegal offset. Symmetry would be the convenient assumption
	// and it is wrong here.
	std::uint32_t v = 0;
	EXPECT_EQ(f.read(reg::kMfcLsa, v), AccessResult::unknown_register);
}

TEST(SpuMmio, ARegisterWithNoWriteSideIsUnknownOnWrite)
{
	Fixture f;

	// `kSpuOutMbox` is read-only: no arm in the write switch.
	EXPECT_EQ(f.write(reg::kSpuOutMbox, 0), AccessResult::unknown_register);
	// `kSpuStatus` is readable but not writable upstream.
	EXPECT_EQ(f.write(reg::kSpuStatus, 0), AccessResult::unknown_register);
	// `kSpuMboxStatus` likewise.
	EXPECT_EQ(f.write(reg::kSpuMboxStatus, 0), AccessResult::unknown_register);
	// `kMfcQStatus` is a constant, not a register.
	EXPECT_EQ(f.write(reg::kMfcQStatus, 0), AccessResult::unknown_register);
}

// ---------------------------------------------------------------------------
// MFC proxy command commit
// ---------------------------------------------------------------------------

TEST(SpuMmio, ACommandWithNoFieldsWrittenIsASequenceError)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1u); // MFC_PPU_DMA_CMD_SEQUENCE_ERROR
}

TEST(SpuMmio, APartialCommandIsASequenceErrorAndStaysPartial)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.write(reg::kMfcLsa, 0x80), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kMfcEal, 0x1000), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1u);

	// The reference does not clear the write-state mask on the error path
	// (`RawSPUThread.cpp:115-116`), so the command is still half-written and
	// reading again reports the same thing rather than committing a partial command.
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1u);
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0x03u);
}

TEST(SpuMmio, CompletingTheCommandCommitsIt)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.write(reg::kMfcLsa, 0x80), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kMfcEah, 0), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kMfcEal, 0x1000), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kMfcSizeTag, (4u << 16) | 3u), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0x0Fu);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1u); // still missing the command byte

	EXPECT_EQ(f.write(reg::kMfcClassCmd, mfc::BARRIER), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0x1Fu);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x0u); // MFC_PPU_DMA_CMD_ENQUEUE_SUCCESSFUL

	// Committing clears the mask, so the next commit needs all five again.
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0x00u);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1u);
}

TEST(SpuMmio, FieldWriteMasksMatchTheReference)
{
	Fixture f;

	// lsa is masked to the local store (`RawSPUThread.cpp:~290`).
	EXPECT_EQ(f.write(reg::kMfcLsa, 0xFFFFFFFFu), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_cmd.lsa, kLs - 1);

	// tag is 5 bits and size is 15 bits at bit 16.
	EXPECT_EQ(f.write(reg::kMfcSizeTag, 0xFFFFFFFFu), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_cmd.tag, 0x1Fu);
	EXPECT_EQ(f.state.mfc_prxy_cmd.size, 0x7FFFu);

	// eah and eal are unmasked.
	EXPECT_EQ(f.write(reg::kMfcEah, 0xDEADBEEFu), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kMfcEal, 0xCAFEBABEu), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_cmd.eah, 0xDEADBEEFu);
	EXPECT_EQ(f.state.mfc_prxy_cmd.eal, 0xCAFEBABEu);

	// cmd is a byte.
	EXPECT_EQ(f.write(reg::kMfcClassCmd, 0x12345678u), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_cmd.cmd, 0x78u);
}

TEST(SpuMmio, ClassCommandAndCmdStatusShareAnAddress)
{
	Fixture f;
	std::uint32_t v = 0xFFFFFFFFu;

	// 0x3014 is both `MFC_Class_CMD_offs` and `MFC_CMDStatus_offs`: writing builds
	// the command, reading commits it. A device that gave them separate addresses
	// would be a plausible-looking invention.
	EXPECT_EQ(f.write(reg::kMfcClassCmd, mfc::BARRIER), AccessResult::ok);
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0x10u);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1u);
}

TEST(SpuMmio, BarrierEieioAndSyncCommitSuccessfully)
{
	for (std::uint32_t cmd : {mfc::BARRIER, mfc::EIEIO, mfc::SYNC})
	{
		Fixture f;
		f.arm_command(cmd, /*size=*/ 0);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok) << "cmd " << std::hex << cmd;
		EXPECT_EQ(v, 0x0u) << "cmd " << std::hex << cmd;
	}
}

TEST(SpuMmio, ProxyBarrierCommitHasNoGuestVisibleSideEffects)
{
	for (std::uint32_t cmd : {mfc::BARRIER, mfc::EIEIO, mfc::SYNC})
	{
		Fixture f;
		f.state.npc = 0x1234u;
		f.state.run_ctrl = 0u;
		f.state.mfc_tag_completed = 1u << 2;
		f.state.mfc_tag_stat = 0xA5u;
		f.state.mfc_tag_stat_valid = false;
		f.state.mfc_atomic_stat = mfcatomic::GETLLAR_SUCCESS;
		f.state.mfc_atomic_stat_valid = false;
		f.state.event_status = spevent::SIGNAL_1;
		f.state.event_count = false;
		f.arm_command(cmd, 0);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok) << "cmd " << std::hex << cmd;
		EXPECT_EQ(v, mfcstatus::ENQUEUE_SUCCESSFUL) << "cmd " << std::hex << cmd;
		EXPECT_EQ(f.state.mfc_prxy_write_state, 0u);
		EXPECT_EQ(f.state.npc, 0x1234u);
		EXPECT_EQ(f.state.run_ctrl, 0u);
		EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
		EXPECT_EQ(f.state.mfc_tag_completed, 1u << 2);
		EXPECT_EQ(f.state.mfc_tag_stat, 0xA5u);
		EXPECT_FALSE(f.state.mfc_tag_stat_valid);
		EXPECT_FALSE(f.state.mfc_atomic_stat_valid);
		EXPECT_EQ(f.state.event_status, spevent::SIGNAL_1);
		EXPECT_FALSE(f.state.event_count);
		EXPECT_EQ(spu_pending_mfc_count(f.state), 0u);
		EXPECT_EQ(f.state.mfc_size, 0u);
	}
}

TEST(SpuMmio, ProxyBarrierLeavesWriteStateClearedAndNextReadIsSequenceError)
{
	Fixture f;
	f.write(reg::kMfcClassCmd, mfc::BARRIER);
	std::uint32_t v = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, mfcstatus::SEQUENCE_ERROR);
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0x10u);

	f.arm_command(mfc::BARRIER, 0);
	v = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(f.state.mfc_prxy_write_state, 0u);

	v = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, mfcstatus::SEQUENCE_ERROR);
}

TEST(SpuMmio, ProxyBarrierDoesNotDrainPendingSpuMfcWork)
{
	Fixture f;
	std::uint8_t pat[16];
	for (std::uint32_t i = 0; i < 16; i++)
	{
		pat[i] = static_cast<std::uint8_t>(0xC0 + i);
	}
	f.state.ls.copy_in(0x1000, pat, sizeof(pat));
	f.state.mfc_async_enabled = true;
	spu_write_channel(f.state, spuch::MFC_WR_TAG_UPDATE, mfctag::UPDATE_ANY);
	spu_write_channel(f.state, spuch::MFC_LSA, 0x1000);
	spu_write_channel(f.state, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(f.state, spuch::MFC_SIZE, 16);
	spu_write_channel(f.state, spuch::MFC_TAGID, 3);
	spu_write_channel(f.state, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(f.state), 1u);

	f.arm_command(mfc::BARRIER, 0);
	std::uint32_t v = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
	EXPECT_EQ(v, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(spu_pending_mfc_count(f.state), 1u);
	EXPECT_FALSE(f.state.mfc_tag_stat_valid);
	EXPECT_EQ(f.mem.cptr(0x00100000)[0], 0u);

	EXPECT_EQ(spu_progress_mfc(f.state), 1u);
	EXPECT_EQ(spu_pending_mfc_count(f.state), 0u);
	EXPECT_TRUE(f.state.mfc_tag_stat_valid);
	EXPECT_EQ(f.state.mfc_tag_stat, 1u << 3);
	EXPECT_EQ(std::memcmp(f.mem.cptr(0x00100000), pat, sizeof(pat)), 0);
}

TEST(SpuMmio, ProxyPutBarrierThenGetPreservesVisibleByteOrder)
{
	Fixture f;
	std::uint32_t status = 0xFFu;
	for (std::uint32_t i = 0; i < 16; i++)
	{
		f.state.ls.data[0x40 + i] = static_cast<std::uint8_t>(0xD0 + i);
		f.state.ls.data[0x80 + i] = 0u;
	}
	std::memset(f.mem.ptr(0x2000), 0, 16);

	f.arm_command(mfc::PUT, 16, 1, 0x40, 0x2000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);

	f.arm_command(mfc::BARRIER, 0);
	status = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);

	f.arm_command(mfc::GET, 16, 2, 0x80, 0x2000);
	status = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(std::memcmp(f.state.ls.data.data() + 0x80, f.state.ls.data.data() + 0x40, 16), 0);
	EXPECT_EQ(std::memcmp(f.mem.cptr(0x2000), f.state.ls.data.data() + 0x40, 16), 0);
}

TEST(SpuMmio, QStatusStaysConstantAcrossProxyBarrierAndPendingWork)
{
	Fixture f;
	std::uint32_t v = 0;
	EXPECT_EQ(f.read(reg::kMfcQStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x80000008u);

	f.state.mfc_async_enabled = true;
	std::uint8_t pat[16];
	for (std::uint32_t i = 0; i < 16; i++)
	{
		pat[i] = static_cast<std::uint8_t>(0xE0 + i);
	}
	f.state.ls.copy_in(0x1000, pat, sizeof(pat));
	spu_write_channel(f.state, spuch::MFC_LSA, 0x1000);
	spu_write_channel(f.state, spuch::MFC_EAL, 0x00100000);
	spu_write_channel(f.state, spuch::MFC_SIZE, 16);
	spu_write_channel(f.state, spuch::MFC_TAGID, 4);
	spu_write_channel(f.state, spuch::MFC_CMD, mfccmd::PUT);
	ASSERT_EQ(spu_pending_mfc_count(f.state), 1u);

	f.arm_command(mfc::BARRIER, 0);
	std::uint32_t status = 0xFFu;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);

	v = 0;
	EXPECT_EQ(f.read(reg::kMfcQStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x80000008u);
}

TEST(SpuMmio, SdcrTAndSdcrTstCommitSuccessfully)
{
	for (std::uint32_t cmd : {mfc::SDCRT, mfc::SDCRTST})
	{
		Fixture f;
		f.arm_command(cmd);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok) << "cmd " << std::hex << cmd;
		EXPECT_EQ(v, 0x0u) << "cmd " << std::hex << cmd;
	}
}

TEST(SpuMmio, ProxyPutMovesLocalStoreToMainMemory)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	for (std::uint32_t i = 0; i < 16; i++)
	{
		f.state.ls.data[0x40 + i] = static_cast<std::uint8_t>(0xA0 + i);
	}
	// Poison a window wider than the transfer on both sides, so a transfer that
	// over- or under-runs is visible at the bytes just outside it.
	std::memset(f.mem.ptr(0x2000) - 8, 0x5A, 16 + 16);

	f.arm_command(mfc::PUT, /*size=*/ 16, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ 0x2000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_FALSE(f.state.halted);

	const std::uint8_t* const ram = f.mem.cptr(0x2000);
	for (std::uint32_t i = 0; i < 16; i++)
	{
		EXPECT_EQ(ram[i], static_cast<std::uint8_t>(0xA0 + i)) << "byte " << i;
	}

	// The transfer must not spill past `size` in either buffer.
	EXPECT_EQ(ram[-1], 0x5Au);
	EXPECT_EQ(f.state.ls.data[0x40 - 1], 0x00u);
	EXPECT_EQ(ram[16], 0x5Au);
	EXPECT_EQ(f.state.ls.data[0x40 + 16], 0x00u);
}

TEST(SpuMmio, ProxyGetMovesMainMemoryToLocalStore)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	for (std::uint32_t i = 0; i < 16; i++)
	{
		f.mem.ptr(0x3000)[i] = static_cast<std::uint8_t>(0x10 + i);
	}
	// Poison the local store so a no-op GET is distinguishable.
	std::memset(f.state.ls.data.data() + 0x80 - 8, 0xC3, 16 + 16);

	f.arm_command(mfc::GET, /*size=*/ 16, /*tag=*/ 1, /*lsa=*/ 0x80, /*eal=*/ 0x3000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_FALSE(f.state.halted);

	for (std::uint32_t i = 0; i < 16; i++)
	{
		EXPECT_EQ(f.state.ls.data[0x80 + i], static_cast<std::uint8_t>(0x10 + i)) << "byte " << i;
	}
	EXPECT_EQ(f.state.ls.data[0x80 - 1], 0xC3u);
	EXPECT_EQ(f.state.ls.data[0x80 + 16], 0xC3u);
}

TEST(SpuMmio, SdcrzZeroFillsWithoutReadingTheLocalStore)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	std::memset(f.mem.ptr(0x4000) - 8, 0xFF, 8 + 16);
	// The local store is deliberately non-zero: SDCRZ substitutes a zero buffer for
	// the transfer *source* (`SPUThread.cpp:2144`), so none of this may appear at the
	// destination. A PUT of the local store would put it there.
	for (std::uint32_t i = 0; i < 8; i++)
	{
		f.state.ls.data[0xC0 + i] = 0x77;
	}

	f.arm_command(mfc::SDCRZ, /*size=*/ 8, /*tag=*/ 1, /*lsa=*/ 0xC0, /*eal=*/ 0x4000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_FALSE(f.state.halted);

	for (std::uint32_t i = 0; i < 8; i++)
	{
		EXPECT_EQ(f.mem.cptr(0x4000)[i], 0x00u) << "byte " << i;
	}
	// Untouched beyond the requested size, and the local store is left alone.
	EXPECT_EQ(f.mem.cptr(0x4000)[8], 0xFFu);
	EXPECT_EQ(f.mem.cptr(0x4000)[-1], 0xFFu);
	EXPECT_EQ(f.state.ls.data[0xC0], 0x77u);
}

TEST(SpuMmio, AZeroSizedTransferMovesNothing)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	f.state.ls.data[0x40] = 0xEE;
	std::memset(f.mem.ptr(0x5000), 0x5A, 8);

	// `do_dma_transfer` is only called when `cmd.size` is non-zero
	// (`RawSPUThread.cpp:156`), so a zero size is a successful no-op -- not a
	// zero-length write and not a fault.
	f.arm_command(mfc::PUT, /*size=*/ 0, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ 0x5000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_FALSE(f.state.halted);
	EXPECT_EQ(f.mem.cptr(0x5000)[0], 0x5Au);
}

TEST(SpuMmio, DirectionIgnoresTheBarrierFenceAndStartBits)
{
	// `do_dma_transfer` strips BARRIER|FENCE|START before comparing against
	// `MFC_GET_CMD` (`SPUThread.cpp:2044`). If those bits were compared as part of the
	// command byte, GETB (0x41) would be misread as a PUT and copy the wrong way --
	// silent data corruption rather than a rejected command.
	//
	// These are the bits one at a time, and that is the whole point: the reference's
	// *dispatch* switch matches the raw command byte, so the only byte values that
	// reach `do_dma_transfer` are the ones it also lists -- GETB, GETF, GETS and
	// friends already have one of these bits set. Setting all three at once produces
	// 0x4B, which is not a command at all; that case is pinned separately below
	// because "the direction strips bits" and "the dispatch accepts any bit
	// combination" are different claims and only the first one is true.
	//
	// Typed as uint32_t rather than left to deduce: the masks are `u8` and the
	// literal is `unsigned`, so a braced list mixing them has no common type.
	constexpr std::uint32_t kExtras[] = {
	    0x00u,
	    mfccmd::BARRIER_MASK, // GET -> GETB
	    mfccmd::FENCE_MASK,   // GET -> GETF
	    mfccmd::START_MASK,   // GET -> GETS
	};
	for (std::uint32_t extra : kExtras)
	{
		// GET with the bits set must still read memory into the local store.
		{
			Fixture f;
			std::uint32_t status = 0xFFu;
			f.mem.ptr(0x6000)[0] = 0x3C;
			std::memset(f.state.ls.data.data() + 0x90, 0x00, 4);
			f.arm_command(mfc::GET | extra, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x90,
			              /*eal=*/ 0x6000);
			EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
			EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL) << "extra 0x" << std::hex << extra;
			EXPECT_EQ(f.state.ls.data[0x90], 0x3Cu) << "extra 0x" << std::hex << extra;
			// A GET must not write to memory.
			EXPECT_EQ(f.mem.cptr(0x6000)[1], 0x00u);
		}

		// PUT with the bits set must still write the local store out to memory.
		{
			Fixture f;
			std::uint32_t status = 0xFFu;
			f.state.ls.data[0xA0] = 0x7B;
			std::memset(f.mem.ptr(0x7000), 0x00, 4);
			f.arm_command(mfc::PUT | extra, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0xA0,
			              /*eal=*/ 0x7000);
			EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
			EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL) << "extra 0x" << std::hex << extra;
			EXPECT_EQ(f.mem.cptr(0x7000)[0], 0x7Bu) << "extra 0x" << std::hex << extra;
			// A PUT must not pull memory into the local store.
			EXPECT_EQ(f.state.ls.data[0xA1], 0x00u);
		}
	}
}

TEST(SpuMmio, AnOutOfBoundsTransferFaultsButStillReportsSuccess)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	f.state.ls.data[0x40] = 0x99;
	// 0xE0000000 is the RawSPU window, not RAM. Worth pinning *why* it faults: the
	// reference calls `do_dma_transfer(nullptr, cmd, ls)`, and that function's
	// register-routing branch is guarded on `_this` being non-null
	// (`SPUThread.cpp:2067`), which it is not for a proxy command. So a proxy
	// transfer into the window is an ordinary memory access to an address with no
	// memory behind it, and faults. It does *not* get register semantics.
	f.arm_command(mfc::PUT, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ kBase);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_TRUE(f.state.halted);
	EXPECT_TRUE(f.state.illegal);
}

TEST(SpuMmio, AGetPastTheEndOfTheLocalStoreFaults)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	// lsa 0x3FFFF with size 4 runs one byte past the end of the 0x40000-byte local
	// store. Note lsa 0x3FFFC would *not* fault: 0x3FFFC + 4 == 0x40000 exactly, and
	// `spu_dma_transfer` tests `ls_base + size > kLsSize`, so a transfer that ends
	// precisely on the boundary is in bounds.
	f.arm_command(mfc::GET, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ kLs - 1, /*eal=*/ 0x8000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_TRUE(f.state.halted);
}

TEST(SpuMmio, ACommandByteWithEveryMaskBitIsStillNotACommand)
{
	// The companion to the test above, and the reason it is worth having. GET is
	// 0x40, so GET|BARRIER|FENCE|START is 0x4B. The direction derivation in
	// `do_dma_transfer` would happily strip those bits and call it a GET -- but the
	// dispatch switch that decides *whether to call* `do_dma_transfer` matches the raw
	// byte, and 0x4B is in none of its cases. So it is an illegal offset.
	//
	// Two different masks in two different places, and only one of them is generous.
	constexpr std::uint32_t kAllBits = mfccmd::BARRIER_MASK | mfccmd::FENCE_MASK | mfccmd::START_MASK;

	{
		Fixture f;
		f.arm_command(mfc::GET | kAllBits, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x90,
		              /*eal=*/ 0x6000);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::unknown_register);
		// The write state is already cleared. The reference copies the command and
		// zeroes `mfc_prxy_write_state` *before* the dispatch switch
		// (`RawSPUThread.cpp:110-111`), so an unrecognised command byte leaves it at
		// zero -- unlike a *partial* write, which returns early and keeps the mask
		// (`RawSPUThread.cpp:113-117`). The PPU has to rewrite all five fields again.
		EXPECT_EQ(f.state.mfc_prxy_write_state, 0x00u);
	}

	// The same for PUT: 0x20 | 0x0B is 0x2B, which is not a command either.
	{
		Fixture f;
		f.arm_command(mfc::PUT | kAllBits, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x90,
		              /*eal=*/ 0x6000);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::unknown_register);
	}

	// Whereas each single-bit form is a real command and does transfer.
	EXPECT_EQ(mfc::GET | mfccmd::BARRIER_MASK, mfc::GETB);
	EXPECT_EQ(mfc::GET | mfccmd::FENCE_MASK, mfc::GETF);
	EXPECT_EQ(mfc::GET | mfccmd::START_MASK, mfc::GETS);
	EXPECT_EQ(mfc::PUT | mfccmd::START_MASK, mfc::PUTS);
}

TEST(SpuMmio, AZeroSizedTransferIsNotEvenBoundsChecked)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	// `do_dma_transfer` is called only when `cmd.size` is non-zero
	// (`RawSPUThread.cpp:156`), so a zero size short-circuits *before* any address
	// validation. That is observable: a zero-sized transfer to an address with no
	// memory behind it succeeds, where a one-byte transfer to the same address
	// faults. Worth pinning because the obvious "harmless no-op" and "silently
	// skipped validation" look identical from the status word alone.
	f.arm_command(mfc::PUT, /*size=*/ 0, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ kBase);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_FALSE(f.state.halted);

	// The same address with a non-zero size does fault.
	{
		Fixture g;
		g.arm_command(mfc::PUT, /*size=*/ 1, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ kBase);
		EXPECT_EQ(g.read(reg::kMfcCmdStatus, status), AccessResult::ok);
		EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
		EXPECT_TRUE(g.state.halted);
	}

	// ...and so does a transfer that merely *ends* past the end of RAM.
	{
		Fixture g;
		g.arm_command(mfc::SDCRZ, /*size=*/ 8, /*tag=*/ 1, /*lsa=*/ 0x40,
		              /*eal=*/ static_cast<std::uint32_t>(memory::MemorySpace::kRamSize) - 4);
		EXPECT_EQ(g.read(reg::kMfcCmdStatus, status), AccessResult::ok);
		EXPECT_TRUE(g.state.halted);
	}
}

TEST(SpuMmio, SdcrzToAnUnmappedAddressFaults)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	// SDCRZ goes through its own bounds check rather than `spu_dma_transfer`, so it
	// needs one of its own. Without it a zero fill into an unmapped address would be
	// a silent no-op rather than a fault.
	f.arm_command(mfc::SDCRZ, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ kBase);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_TRUE(f.state.halted);
	EXPECT_TRUE(f.state.illegal);
}

TEST(SpuMmio, SdcrzWithNoAttachedMemoryFaults)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	// The SPU is not attached to a `MemorySpace`. That is a fault, not a silent skip:
	// a zero fill with nowhere to write is a broken SPU, and the reference reaches
	// `vm::_ptr` unconditionally here.
	f.state.attach_memory(nullptr);

	f.arm_command(mfc::SDCRZ, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ 0x9000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_TRUE(f.state.halted);
}

TEST(SpuMmio, TransferCommandsCommitSuccessfully)
{
	// Every command in the PUT/GET group the reference dispatches on. `size` is
	// non-zero for these, which upstream means "perform the transfer".
	for (std::uint32_t cmd : {mfc::PUT, mfc::PUTB, mfc::PUTF, mfc::PUTS, mfc::PUTBS,
	                          mfc::PUTFS, mfc::PUTR, mfc::PUTRB, mfc::PUTRF, mfc::GET,
	                          mfc::GETB, mfc::GETF, mfc::GETS, mfc::GETBS, mfc::GETFS,
	                          mfc::SDCRZ})
	{
		Fixture f;
		f.arm_command(cmd, /*size=*/ 16);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok)
			<< "cmd 0x" << std::hex << cmd;
		EXPECT_EQ(v, 0x0u) << "cmd 0x" << std::hex << cmd;
		// The status word is the PPU's only feedback, so it must not be the thing
		// that reports a bad address -- the SPU fault is.
		EXPECT_FALSE(f.state.halted) << "cmd 0x" << std::hex << cmd;
	}
}

TEST(SpuMmio, SignalNotificationCommitsOnlyAtSizeFour)
{
	{
		Fixture f;
		f.arm_command(mfc::SNDSIG, /*size=*/ 4);
		std::uint32_t v = 0xFFu;
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::ok);
		EXPECT_EQ(v, 0x0u);
	}
	for (std::uint32_t cmd : {mfc::SNDSIG, mfc::SNDSIGB, mfc::SNDSIGF})
	{
		Fixture f;
		f.arm_command(cmd, /*size=*/ 8);
		std::uint32_t v = 0;
		// A wrong size is reported as an *illegal offset*, not a status code
		// (`RawSPUThread.cpp:131-135` falls out of the switch). So the PPU gets
		// `unknown_register` and a thread halt rather than an error code it could
		// have handled. Odd, but it is the observable behaviour.
		EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::unknown_register)
			<< "cmd 0x" << std::hex << cmd;
	}
}

TEST(SpuMmio, AnUnknownCommandIsAnIllegalOffset)
{
	Fixture f;
	f.arm_command(/*cmd=*/ 0x11, /*size=*/ 0);
	std::uint32_t v = 0;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::unknown_register);
}

TEST(SpuMmio, TheStartMaskAloneIsNotACommand)
{
	// 0x08 is `MFC_START_MASK`, not a command. Upstream it falls to `default:` and
	// the offset is reported illegal.
	Fixture f;
	f.arm_command(mfccmd::START_MASK, /*size=*/ 0);
	std::uint32_t v = 0;
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, v), AccessResult::unknown_register);
}

// ---------------------------------------------------------------------------
// Read-only registers
// ---------------------------------------------------------------------------

TEST(SpuMmio, QStatusIsAConstant)
{
	Fixture f;
	std::uint32_t v = 0;

	// `MFC_PROXY_COMMAND_QUEUE_EMPTY_FLAG | 8`, a literal in the reference.
	EXPECT_EQ(f.read(reg::kMfcQStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x80000008u);
	EXPECT_EQ(f.read(reg::kMfcQStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x80000008u); // does not change on repeat
}

TEST(SpuMmio, QueryTypeReadsZero)
{
	Fixture f;
	std::uint32_t v = 0xFFFFFFFFu;
	EXPECT_EQ(f.read(reg::kPrxyQueryType, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
}

TEST(SpuMmio, QueryMaskReadsBackWhatWasWritten)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.write(reg::kPrxyQueryMask, 0xDEADBEEFu), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kPrxyQueryMask, v), AccessResult::ok);
	EXPECT_EQ(v, 0xDEADBEEFu);
}

TEST(SpuMmio, TagStatusReturnsTheQueryMask)
{
	Fixture f;
	std::uint32_t v = 0;

	// `Prxy_TagStatus_offs` returns `mfc_prxy_mask`, the same field as
	// `Prxy_QueryMask_offs` (`RawSPUThread.cpp:192` and :244). Two names, one
	// field. Reproduced, and pinned so it is not "fixed" later.
	EXPECT_EQ(f.write(reg::kPrxyQueryMask, 0x12345678u), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kPrxyTagStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x12345678u);
	EXPECT_EQ(f.read(reg::kPrxyQueryMask, v), AccessResult::ok);
	EXPECT_EQ(v, 0x12345678u);
}

TEST(SpuMmio, QueryTypeRejectsValuesAboveTwo)
{
	Fixture f;

	// 0..2 accepted (`RawSPUThread.cpp:346`); larger is an illegal offset, not a
	// clamp. `Prxy_QueryType` has a read side, so reading it back stays legal even
	// after a rejected write.
	for (std::uint32_t v : {0u, 1u, 2u})
	{
		EXPECT_EQ(f.write(reg::kPrxyQueryType, v), AccessResult::ok) << "value " << v;
	}
	for (std::uint32_t v : {3u, 4u, 0xFFFFFFFFu})
	{
		EXPECT_EQ(f.write(reg::kPrxyQueryType, v), AccessResult::unknown_register)
			<< "value " << v;
	}
	std::uint32_t read_back = 0xFFu;
	EXPECT_EQ(f.read(reg::kPrxyQueryType, read_back), AccessResult::ok);
}

TEST(SpuMmio, StatusReadsBackTheStoredWord)
{
	Fixture f;
	std::uint32_t v = 0;

	f.state.status = 0x12345678u;
	EXPECT_EQ(f.read(reg::kSpuStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0x12345678u);
}

// ---------------------------------------------------------------------------
// Mailboxes
// ---------------------------------------------------------------------------

TEST(SpuMmio, InMboxWritePushesAndOutMboxReadPops)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.write(reg::kSpuInMbox, 0xAABBCCDDu), AccessResult::ok);
	EXPECT_EQ(f.state.in_mbox_count, 1u);
	EXPECT_EQ(f.state.in_mbox[0], 0xAABBCCDDu);

	// A PPU-written inbound mailbox is read by the SPU through channel 1, not
	// through MMIO; `kSpuOutMbox` is the other direction. The first MMIO write above
	// already put one value in, so these two bring it to three.
	f.state.push_in_mailbox(1);
	f.state.push_in_mailbox(2);
	EXPECT_EQ(f.state.in_mbox_count, 3u);
	EXPECT_EQ(f.write(reg::kSpuInMbox, 3), AccessResult::ok);
	EXPECT_EQ(f.state.in_mbox_count, 4u);
	EXPECT_EQ(f.state.in_mbox[3], 3u);

	// Outbound: the SPU pushes through channel 27, the PPU pops through MMIO.
	f.state.push_out_mailbox(0x11111111u);
	EXPECT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 0x11111111u);
	EXPECT_EQ(f.state.out_mbox_count, 0u);
}

TEST(SpuMmio, ReadingAnEmptyOutMboxYieldsZero)
{
	Fixture f;
	std::uint32_t v = 0xFFFFFFFFu;

	// `atomic_queue::pop()` on an empty queue returns a default-constructed value,
	// so this is zero and not an error.
	EXPECT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
	EXPECT_EQ(f.state.out_mbox_count, 0u);
}

TEST(SpuMmio, OutMboxReadsTheSingleQueuedValue)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_TRUE(f.state.push_out_mailbox(0x11111111u));
	EXPECT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 0x11111111u);
	EXPECT_EQ(f.state.out_mbox_count, 0u);
}

TEST(SpuMmio, TheOutMboxHoldsOneValueNotAFourDeepQueue)
{
	Fixture f;

	// The outbound mailbox is depth 1. A second push while a value is unread is
	// dropped, so a device that modelled it as a four-deep FIFO would let a guest
	// read back a stale value the SPU never re-sent.
	EXPECT_TRUE(f.state.push_out_mailbox(1));
	EXPECT_FALSE(f.state.push_out_mailbox(2));
	EXPECT_EQ(f.state.out_mbox_count, 1u);

	std::uint32_t v = 0;
	EXPECT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 1u); // the second push never happened

	// Freed again after the pop.
	EXPECT_TRUE(f.state.push_out_mailbox(2));
	EXPECT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 2u);
}

TEST(SpuMmio, TheInterruptMboxAlsoHoldsOneValue)
{
	Fixture f;
	EXPECT_TRUE(f.state.push_out_intr_mailbox(9));
	EXPECT_FALSE(f.state.push_out_intr_mailbox(10));
	EXPECT_EQ(f.state.out_intr_mbox_count, 1u);

	std::uint32_t v = 0;
	EXPECT_TRUE(f.state.pop_out_intr_mailbox(v));
	EXPECT_EQ(v, 9u);
}

TEST(SpuMmio, InterruptMboxPopClearsWaitOnlyOnSuccessfulMatchingPop)
{
	Fixture f;
	u32 value = 0;

	f.state.set_channel_wait(SpuChannelWaitKind::OutIntrMailbox);
	EXPECT_FALSE(f.state.pop_out_intr_mailbox(value));
	EXPECT_TRUE(f.state.channel_waiting(SpuChannelWaitKind::OutIntrMailbox));

	ASSERT_TRUE(f.state.push_out_intr_mailbox(0x1234u));
	f.state.set_channel_wait(SpuChannelWaitKind::OutMailbox);
	EXPECT_TRUE(f.state.pop_out_intr_mailbox(value));
	EXPECT_EQ(value, 0x1234u);
	EXPECT_TRUE(f.state.channel_waiting(SpuChannelWaitKind::OutMailbox));
	EXPECT_FALSE(f.state.channel_waiting(SpuChannelWaitKind::OutIntrMailbox));

	ASSERT_TRUE(f.state.push_out_intr_mailbox(0x5678u));
	f.state.set_channel_wait(SpuChannelWaitKind::OutIntrMailbox);
	EXPECT_TRUE(f.state.pop_out_intr_mailbox(value));
	EXPECT_EQ(value, 0x5678u);
	EXPECT_FALSE(f.state.channel_waiting());
}

TEST(SpuMmio, MboxStatusCountsFreeInboundSlots)
{
	Fixture f;
	std::uint32_t v = 0;

	// Byte 1 is `4 - in_count`, i.e. *free* slots, not used ones
	// (`RawSPUThread.cpp:229`). Reading it as a used count inverts the field.
	EXPECT_EQ(f.read(reg::kSpuMboxStatus, v), AccessResult::ok);
	EXPECT_EQ(v, (4u << 8));

	EXPECT_EQ(f.write(reg::kSpuInMbox, 0), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kSpuMboxStatus, v), AccessResult::ok);
	EXPECT_EQ(v, (3u << 8));

	for (int i = 0; i < 3; i++)
	{
		EXPECT_EQ(f.write(reg::kSpuInMbox, 0), AccessResult::ok);
	}
	EXPECT_EQ(f.state.in_mbox_count, 4u);
	EXPECT_EQ(f.read(reg::kSpuMboxStatus, v), AccessResult::ok);
	EXPECT_EQ(v, 0u); // no free inbound slots left
}

TEST(SpuMmio, MboxStatusReportsOutboundAndInterruptCounts)
{
	Fixture f;
	std::uint32_t v = 0;

	// Byte 0 (plain outbound) and byte 2 (interrupt outbound) are two independent
	// counts. An earlier draft pushed one value onto each queue, which made byte 0
	// and byte 2 equal -- and a mutation that swapped the two fields still passed,
	// because the test could not tell them apart. Each phase below therefore leaves
	// exactly one of the two counts non-zero, so a swap is caught in either
	// direction.
	//
	// The outbound mailbox is depth-1 upstream, so byte 0 cannot be pushed past 1 and
	// the asymmetry has to come from draining one queue rather than filling the other.

	// Plain outbound occupied, interrupt outbound empty.
	EXPECT_TRUE(f.state.push_out_mailbox(1));
	EXPECT_EQ(f.read(reg::kSpuMboxStatus, v), AccessResult::ok);
	EXPECT_EQ(v & 0xFFu, 1u);         // byte 0: outbound count
	EXPECT_EQ((v >> 8) & 0xFFu, 4u);  // byte 1: free inbound slots, 4 - 0
	EXPECT_EQ((v >> 16) & 0xFFu, 0u); // byte 2: interrupt outbound count
	EXPECT_EQ(v >> 24, 0u);           // nothing above byte 2

	// Drain the plain queue, then fill the interrupt one: now byte 0 is 0 and byte 2
	// is 1, the mirror image of the phase above.
	std::uint32_t popped = 0;
	EXPECT_TRUE(f.state.pop_out_mailbox(popped));
	EXPECT_EQ(popped, 1u);
	EXPECT_TRUE(f.state.push_out_intr_mailbox(9));
	EXPECT_EQ(f.read(reg::kSpuMboxStatus, v), AccessResult::ok);
	EXPECT_EQ(v & 0xFFu, 0u);
	EXPECT_EQ((v >> 8) & 0xFFu, 4u);
	EXPECT_EQ((v >> 16) & 0xFFu, 1u);
	EXPECT_EQ(v >> 24, 0u);

	// Both occupied, and one inbound slot taken, so all three bytes differ at once.
	EXPECT_TRUE(f.state.push_out_mailbox(2));
	EXPECT_EQ(f.write(reg::kSpuInMbox, 0x55u), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kSpuMboxStatus, v), AccessResult::ok);
	EXPECT_EQ(v & 0xFFu, 1u);
	EXPECT_EQ((v >> 8) & 0xFFu, 3u);
	EXPECT_EQ((v >> 16) & 0xFFu, 1u);
}

TEST(SpuMmio, WritingAFullInMboxIsAcceptedAndDropped)
{
	Fixture f;

	for (int i = 0; i < 4; i++)
	{
		EXPECT_EQ(f.write(reg::kSpuInMbox, 0x1000u + i), AccessResult::ok);
	}
	EXPECT_EQ(f.state.in_mbox_count, 4u);

	// A fifth write is still accepted -- upstream pushes, finds the mailbox full,
	// and asks the CPU to retry. We have no CPU thread to wake, so the value is
	// dropped. The important half is that it is not an error.
	EXPECT_EQ(f.write(reg::kSpuInMbox, 0xFFFFFFFFu), AccessResult::ok);
	EXPECT_EQ(f.state.in_mbox_count, 4u);
	EXPECT_EQ(f.state.in_mbox[3], 0x1003u);
}

TEST(SpuMmio, InMboxWriteClearsChannelWaitOnlyWhenPushSucceeds)
{
	Fixture f;

	f.state.status = kSpuStatusRunning;
	f.state.set_channel_wait(SpuChannelWaitKind::InMailbox);
	ASSERT_EQ(f.write(reg::kSpuInMbox, 0xA5A5A5A5u), AccessResult::ok);
	EXPECT_EQ(f.state.in_mbox_count, 1u);
	EXPECT_FALSE(f.state.channel_waiting());
	EXPECT_NE(f.state.status & kSpuStatusRunning, 0u);

	for (int i = 1; i < 4; i++)
	{
		ASSERT_EQ(f.write(reg::kSpuInMbox, 0xA5A5A5A5u + i), AccessResult::ok);
	}
	f.state.set_channel_wait(SpuChannelWaitKind::InMailbox);
	ASSERT_EQ(f.write(reg::kSpuInMbox, 0xFFFFFFFFu), AccessResult::ok);
	EXPECT_EQ(f.state.in_mbox_count, 4u);
	EXPECT_TRUE(f.state.channel_waiting());
}

TEST(SpuMmio, OutMboxReadClearsChannelWaitOnlyWhenPopSucceeds)
{
	Fixture f;
	std::uint32_t v = 0xFFFFFFFFu;

	f.state.status = kSpuStatusRunning;
	f.state.set_channel_wait(SpuChannelWaitKind::OutMailbox);
	ASSERT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
	EXPECT_TRUE(f.state.channel_waiting());

	ASSERT_TRUE(f.state.push_out_mailbox(0x12345678u));
	ASSERT_EQ(f.read(reg::kSpuOutMbox, v), AccessResult::ok);
	EXPECT_EQ(v, 0x12345678u);
	EXPECT_FALSE(f.state.channel_waiting());
	EXPECT_NE(f.state.status & kSpuStatusRunning, 0u);
}

// ---------------------------------------------------------------------------
// Run control, status, NPC
// ---------------------------------------------------------------------------

TEST(SpuMmio, RunCntlAcceptsExactlyTheRunAndStopRequests)
{
	Fixture f;
	std::uint32_t v = 0;

	// Both requests are accepted, and 0 is a real request in its own right rather
	// than "unset" -- it is the stop request. Pinning 0 explicitly matters: a
	// mutation that accepted only the run request passed the suite for a while,
	// because no test ever wrote a 0 and checked that it was *allowed*.
	EXPECT_EQ(f.write(reg::kSpuRunCntl, kRunCntlStopRequest), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kSpuRunCntl, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
	EXPECT_EQ(f.state.run_ctrl, 0u);

	EXPECT_EQ(f.write(reg::kSpuRunCntl, kRunCntlRunRequest), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kSpuRunCntl, v), AccessResult::ok);
	EXPECT_EQ(v, 1u);
	EXPECT_EQ(f.state.run_ctrl, 1u);

	// Anything outside {0, 1} is the illegal arm, including the near-misses 2 and
	// 0xFFFFFFFF.
	EXPECT_EQ(f.write(reg::kSpuRunCntl, 2), AccessResult::unknown_register);
	EXPECT_EQ(f.write(reg::kSpuRunCntl, 0xFFFFFFFFu), AccessResult::unknown_register);
}

TEST(SpuMmio, RunCntlStoresThenRejectsAnInvalidRequest)
{
	Fixture f;
	std::uint32_t v = 0;

	// Upstream stores `run_ctrl` *before* validating the request
	// (`RawSPUThread.cpp:379-409`), so an invalid value is remembered and readable
	// even though the write is reported illegal. Stored-then-rejected is a real
	// behaviour and worth pinning rather than tidying up.
	EXPECT_EQ(f.write(reg::kSpuRunCntl, 7), AccessResult::unknown_register);
	EXPECT_EQ(f.state.run_ctrl, 7u);
	EXPECT_EQ(f.read(reg::kSpuRunCntl, v), AccessResult::ok);
	EXPECT_EQ(v, 7u);
}

TEST(SpuMmio, NpcIsMaskedOnWrite)
{
	Fixture f;
	std::uint32_t v = 0;

	// Mask 0x3FFFD: the low bit and bit 18 (`RawSPUThread.cpp:416`).
	EXPECT_EQ(f.write(reg::kSpuNpc, 0xFFFFFFFFu), AccessResult::ok);
	EXPECT_EQ(f.state.npc, 0x3FFFDu);
	EXPECT_EQ(f.read(reg::kSpuNpc, v), AccessResult::ok);
	EXPECT_EQ(v, 0x3FFFDu);
}

TEST(SpuMmio, NpcReadsZeroWhileRunning)
{
	Fixture f;
	std::uint32_t v = 0xFFu;

	EXPECT_EQ(f.write(reg::kSpuNpc, 0x1000), AccessResult::ok);
	EXPECT_EQ(f.read(reg::kSpuNpc, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1000u);

	// While RUNNING, reads return zero so a polling guest cannot latch a stale
	// address (`RawSPUThread.cpp:251`).
	f.state.status |= kSpuStatusRunning;
	EXPECT_EQ(f.read(reg::kSpuNpc, v), AccessResult::ok);
	EXPECT_EQ(v, 0u);
	// And the stored NPC is untouched by the read.
	EXPECT_EQ(f.state.npc, 0x1000u);

	f.state.status &= ~kSpuStatusRunning;
	EXPECT_EQ(f.read(reg::kSpuNpc, v), AccessResult::ok);
	EXPECT_EQ(v, 0x1000u);
}

TEST(SpuMmio, NpcWritesAreIgnoredWhileRunning)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.write(reg::kSpuNpc, 0x1000), AccessResult::ok);
	f.state.status |= kSpuStatusRunning;

	// Ignored, but not an error: upstream returns true from the `fetch_op` without
	// setting the value (`RawSPUThread.cpp:416-427`).
	EXPECT_EQ(f.write(reg::kSpuNpc, 0x2000), AccessResult::ok);
	EXPECT_EQ(f.state.npc, 0x1000u);
}

TEST(SpuMmio, StopAndSignalStatusAndNpcAreGuestVisible)
{
	Fixture f;
	std::uint32_t status = 0;
	std::uint32_t npc = 0;

	f.state.ls.write_word(0x1000, 0x1234u);
	f.state.pc = 0x1000;
	ASSERT_TRUE(spu_run(f.state).halted);

	ASSERT_EQ(f.read(reg::kSpuStatus, status), AccessResult::ok);
	EXPECT_EQ(status & kSpuStatusRunning, 0u);
	EXPECT_EQ(status & kSpuStatusStoppedByStop, kSpuStatusStoppedByStop);
	EXPECT_EQ(status & kSpuStatusStoppedByHalt, 0u);
	EXPECT_EQ(status >> 16, 0x1234u);

	ASSERT_EQ(f.read(reg::kSpuNpc, npc), AccessResult::ok);
	EXPECT_EQ(npc, 0x1004u);
}

// ---------------------------------------------------------------------------
// Run control acting on the SPU
// ---------------------------------------------------------------------------

TEST(SpuMmio, ARunRequestStartsTheSpu)
{
	Fixture f;
	std::uint32_t v = 0;

	EXPECT_EQ(f.write(reg::kSpuRunCntl, kRunCntlRunRequest), AccessResult::ok);

	// `try_start(*this)` on the run request (`RawSPUThread.cpp:381-384`).
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
	// And it is visible through the register the guest would actually poll, rather
	// than only in the struct.
	EXPECT_EQ(f.read(reg::kSpuStatus, v), AccessResult::ok);
	EXPECT_EQ(v, kSpuStatusRunning);
}

TEST(SpuMmio, AStopRequestWhileRunningStopsTheSpuImmediately)
{
	Fixture f;

	ASSERT_EQ(f.write(reg::kSpuRunCntl, kRunCntlRunRequest), AccessResult::ok);
	ASSERT_EQ(f.write(reg::kSpuRunCntl, kRunCntlStopRequest), AccessResult::ok);

	// Upstream this write does not return until the SPU has stopped: it sets the stop
	// flag and then spins on `status` until the thread clears RUNNING
	// (`RawSPUThread.cpp:394-404`). There is no thread for the write to join, so the
	// join is synthesized and the *same end state* the spin exists to guarantee is
	// produced here -- that is what a guest depends on when it writes STOP and then
	// reads SPU_Status in the same slice. The alternative -- leaving RUNNING set until
	// the next run loop saw the request -- would make the register report "running"
	// for an SPU whose stop the guest has already been told completed.
	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
	// `cpu_return` (`SPUThread.cpp:1375-1391`): NPC published, no `STOPPED_BY_*` bit.
	EXPECT_EQ(f.state.npc, f.state.pc);   // `pc | interrupts_enabled`, interrupts clear
	EXPECT_EQ(f.state.status & (kSpuStatusStoppedByStop | kSpuStatusStoppedByHalt), 0u);
	// `cpu_flag::stop`, which keeps a later `spu_run` from auto-starting the SPU.
	EXPECT_TRUE(f.state.stop_requested);
}

TEST(SpuMmio, AStopRequestWhileStoppedIsDropped)
{
	Fixture f;

	// No start first, so the guard at `RawSPUThread.cpp:396` is false and the arm does
	// nothing. The point is that nothing is left behind: a request armed here would
	// kill the next run the moment it began.
	EXPECT_EQ(f.write(reg::kSpuRunCntl, kRunCntlStopRequest), AccessResult::ok);
	EXPECT_FALSE(f.state.stop_requested);
	// `run_ctrl` is still stored -- the register records the write either way.
	EXPECT_EQ(f.state.run_ctrl, kRunCntlStopRequest);
}

TEST(SpuMmio, TheStartMaskOnAProxyCommandStartsTheSpu)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	// `try_start(*this)` after the transfer, on any command carrying the bit
	// (`RawSPUThread.cpp:162-165`).
	f.arm_command(mfc::PUTS, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ 0x7000);

	// The transfer still happens -- START is not a transfer modifier.
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(f.mem.cptr(0x7000)[0], 0u);
	// ...and so does the start.
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
}

TEST(SpuMmio, AGetWithTheStartMaskAlsoStartsTheSpu)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	f.mem.ptr(0x7000)[0] = 0x77;
	f.arm_command(mfc::GETS, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ 0x7000);

	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(f.state.ls.data[0x40], 0x77);
	EXPECT_EQ(f.state.status & kSpuStatusRunning, kSpuStatusRunning);
}

TEST(SpuMmio, AProxyCommandWithoutTheStartMaskLeavesTheSpuAlone)
{
	Fixture f;
	std::uint32_t status = 0xFFu;

	f.arm_command(mfc::PUT, /*size=*/ 4, /*tag=*/ 1, /*lsa=*/ 0x40, /*eal=*/ 0x7000);
	EXPECT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);

	EXPECT_EQ(f.state.status & kSpuStatusRunning, 0u);
}

// ---------------------------------------------------------------------------
// Signal notification
// ---------------------------------------------------------------------------

TEST(SpuMmio, SignalNotificationRegistersFeedTheChannels)
{
	Fixture f;

	EXPECT_EQ(f.write(reg::kSpuRdSigNotify1, 0xAAAA5555u), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kSpuRdSigNotify2, 0x5555AAAAu), AccessResult::ok);
	EXPECT_EQ(f.state.sig_notify_1, 0xAAAA5555u);
	EXPECT_EQ(f.state.sig_notify_1_ready, true);
	EXPECT_EQ(f.state.sig_notify_2, 0x5555AAAAu);
	EXPECT_EQ(f.state.sig_notify_2_ready, true);
}

TEST(SpuMmio, SignalNotificationRegistersAreWriteOnly)
{
	Fixture f;
	std::uint32_t v = 0;

	// They are in the write switch only; the read switch does not cover 0x1400C.
	EXPECT_EQ(f.read(reg::kSpuRdSigNotify1, v), AccessResult::unknown_register);
	EXPECT_EQ(f.read(reg::kSpuRdSigNotify2, v), AccessResult::unknown_register);
}

TEST(SpuMmio, ASignalNotifyWriteRaisesTheSpuSignalEvent)
{
	Fixture f;

	// A PPU write reaches the SPU's event status the same way the SPU's own SNDSIG
	// command does: the reference shares one `push_snr` between the two paths
	// (SPUThread.cpp:2002), so a write here has to latch SPU_EVENT_S1/S2 or the SPU
	// would wait on a signal that has already arrived.
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_2, 0u);

	EXPECT_EQ(f.write(reg::kSpuRdSigNotify1, 0xAAAA5555u), AccessResult::ok);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, spevent::SIGNAL_1);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_2, 0u);

	EXPECT_EQ(f.write(reg::kSpuRdSigNotify2, 0x5555AAAAu), AccessResult::ok);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_2, spevent::SIGNAL_2);
}

TEST(SpuMmio, ASignalNotifyRewriteWhilePendingRaisesNoSecondEvent)
{
	Fixture f;

	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 1u), AccessResult::ok);

	// The guest acknowledges the event but has *not* drained the register, so the
	// count stays at one. A second push overwrites the value without increasing the
	// count, and the reference raises an event only on a count increase
	// (SPUThread.cpp:2020-2022) -- so no new event here.
	spu_write_channel(f.state, spuch::EVENT_ACK, spevent::SIGNAL_1);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, 0u);

	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 2u), AccessResult::ok);
	EXPECT_EQ(f.state.sig_notify_1, 2u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, 0u);

	// Draining the register empties it, so the next push is a real new arrival and
	// raises the event again.
	EXPECT_EQ(spu_read_channel(f.state, spuch::SIG_NOTIFY_1), 2u);
	EXPECT_FALSE(f.state.sig_notify_1_ready);
	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 3u), AccessResult::ok);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, spevent::SIGNAL_1);
}

TEST(SpuMmio, SignalNotifyConfigSelectsOrAccumulation)
{
	Fixture f;
	f.state.snr_config = (1ull << 0) | (1ull << 1);

	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 0xF0F00000u), AccessResult::ok);
	spu_write_channel(f.state, spuch::EVENT_ACK, spevent::SIGNAL_1);
	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 0x00005555u), AccessResult::ok);
	EXPECT_EQ(f.state.sig_notify_1, 0xF0F05555u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, 0u);

	ASSERT_EQ(f.write(reg::kSpuRdSigNotify2, 0x0A0A0000u), AccessResult::ok);
	spu_write_channel(f.state, spuch::EVENT_ACK, spevent::SIGNAL_2);
	ASSERT_EQ(f.write(reg::kSpuRdSigNotify2, 0x00005050u), AccessResult::ok);
	EXPECT_EQ(f.state.sig_notify_2, 0x0A0A5050u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_2, 0u);

	EXPECT_EQ(spu_read_channel(f.state, spuch::SIG_NOTIFY_1), 0xF0F05555u);
	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 0x12345678u), AccessResult::ok);
	EXPECT_EQ(f.state.sig_notify_1, 0x12345678u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, spevent::SIGNAL_1);
}

TEST(SpuMmio, SignalNotifyWriteClearsMatchingChannelWaitOnly)
{
	Fixture f;

	f.state.status = kSpuStatusRunning;
	f.state.set_channel_wait(SpuChannelWaitKind::SigNotify1);
	ASSERT_EQ(f.write(reg::kSpuRdSigNotify2, 0x11111111u), AccessResult::ok);
	EXPECT_TRUE(f.state.channel_waiting(SpuChannelWaitKind::SigNotify1));
	EXPECT_TRUE(f.state.sig_notify_2_ready);

	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 0x22222222u), AccessResult::ok);
	EXPECT_FALSE(f.state.channel_waiting());
	EXPECT_EQ(f.state.sig_notify_1, 0x22222222u);
	EXPECT_NE(f.state.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMmio, SignalNotifyWriteWakesEventStatWait)
{
	Fixture f;

	f.state.status = kSpuStatusRunning;
	f.state.event_mask = spevent::SIGNAL_1;
	f.state.set_channel_wait(SpuChannelWaitKind::EventStat);
	ASSERT_EQ(f.write(reg::kSpuRdSigNotify1, 0x22222222u), AccessResult::ok);
	EXPECT_FALSE(f.state.channel_waiting());
	EXPECT_TRUE(f.state.event_count);
	EXPECT_NE(f.state.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMmio, ProxySndsigDeliversLsaWordToSignalNotify1)
{
	Fixture f;

	f.state.ls.write_word(0x40, 0x12345678u);
	f.arm_command(mfc::SNDSIG, 4, 1, 0x40, f.ea(reg::kSpuRdSigNotify1));
	std::uint32_t status = 0;
	ASSERT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(f.state.sig_notify_1, 0x12345678u);
	EXPECT_TRUE(f.state.sig_notify_1_ready);
	EXPECT_NE(f.state.event_status & spevent::SIGNAL_1, 0u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_2, 0u);
}

TEST(SpuMmio, ProxySndsigHonorsSignalNotifyConfig)
{
	Fixture f;
	f.state.snr_config = 1ull;

	f.state.ls.write_word(0x40, 0xF0F00000u);
	f.arm_command(mfc::SNDSIG, 4, 1, 0x40, f.ea(reg::kSpuRdSigNotify1));
	std::uint32_t status = 0;
	ASSERT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	spu_write_channel(f.state, spuch::EVENT_ACK, spevent::SIGNAL_1);

	f.state.ls.write_word(0x80, 0x00005555u);
	f.arm_command(mfc::SNDSIG, 4, 1, 0x80, f.ea(reg::kSpuRdSigNotify1));
	ASSERT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(f.state.sig_notify_1, 0xF0F05555u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMmio, ProxySndsigfDeliversLsaWordToSignalNotify2)
{
	Fixture f;

	f.state.ls.write_word(0x80, 0xABCDEF01u);
	f.arm_command(mfc::SNDSIGF, 4, 1, 0x80, f.ea(reg::kSpuRdSigNotify2));
	std::uint32_t status = 0;
	ASSERT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_EQ(f.state.sig_notify_2, 0xABCDEF01u);
	EXPECT_TRUE(f.state.sig_notify_2_ready);
	EXPECT_NE(f.state.event_status & spevent::SIGNAL_2, 0u);
	EXPECT_EQ(f.state.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMmio, ProxySndsigWakesARdchSignalNotifyWait)
{
	Fixture f;

	f.state.status = kSpuStatusRunning;
	f.state.set_channel_wait(SpuChannelWaitKind::SigNotify1);
	f.state.ls.write_word(0x40, 0x13572468u);
	f.arm_command(mfc::SNDSIGB, 4, 1, 0x40, f.ea(reg::kSpuRdSigNotify1));
	std::uint32_t status = 0;
	ASSERT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	EXPECT_FALSE(f.state.channel_waiting());
	EXPECT_EQ(f.state.sig_notify_1, 0x13572468u);
	EXPECT_NE(f.state.event_status & spevent::SIGNAL_1, 0u);
}

TEST(SpuMmio, ProxySndsigToMainMemoryStillTransfersWord)
{
	Fixture f;

	f.state.ls.write_word(0x40, 0xDEADBEEFu);
	f.arm_command(mfc::SNDSIG, 4, 1, 0x40, 0x1000);
	std::uint32_t status = 0;
	ASSERT_EQ(f.read(reg::kMfcCmdStatus, status), AccessResult::ok);
	EXPECT_EQ(status, mfcstatus::ENQUEUE_SUCCESSFUL);
	std::uint32_t value = 0;
	EXPECT_EQ(f.mem.read_u32(0x1000, value), AccessResult::ok);
	EXPECT_EQ(value, 0xDEADBEEFu);
	EXPECT_FALSE(f.state.sig_notify_1_ready);
	EXPECT_FALSE(f.state.sig_notify_2_ready);
	EXPECT_EQ(f.state.event_status, 0u);
}

TEST(SpuMmio, SignalNotificationRegistersAreInsideTheirOwnSlot)
{
	// 0x1400C and 0x1C00C both exceed the 0xC0000 of register space in a slot, which
	// reads like they must escape into the next slot. They do not: the offsets are
	// measured from `RAW_SPU_PROB_OFFSET`, so they land at 0x5400C and 0x2000C.
	// Pinning the arithmetic keeps a future refactor from "fixing" them outward --
	// and keeps the slot bound in `offset_of` honest.
	EXPECT_LT(kProb + reg::kSpuRdSigNotify1, kSlot);
	EXPECT_LT(kProb + reg::kSpuRdSigNotify2, kSlot);

	Fixture f;
	// Both are reachable through the dispatch layer at slot 0's own addresses.
	std::uint32_t v = 0;
	EXPECT_EQ(f.write(reg::kSpuRdSigNotify1, 0xAAAA5555u), AccessResult::ok);
	EXPECT_EQ(f.write(reg::kSpuRdSigNotify2, 0x5555AAAAu), AccessResult::ok);
	EXPECT_EQ(f.state.sig_notify_1, 0xAAAA5555u);
	EXPECT_EQ(f.state.sig_notify_2, 0x5555AAAAu);

	// Slot 1 has no device, so its copy of the same register is `no_device` -- slot
	// 0's device does not answer across the boundary.
	EXPECT_EQ(f.mem.read_u32(kBase + kSlot + kProb + reg::kSpuRdSigNotify1, v),
	          AccessResult::no_device);
}
