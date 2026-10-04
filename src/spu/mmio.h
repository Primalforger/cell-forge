#pragma once

#include <cstdint>

#include "../memory/memory_space.h"

namespace cellforge::spu {

struct SpuState;

// Register offsets within a RawSPU slot, from RPCS3 `SPUThread.h:152-168`.
//
// These are offsets from `RAW_SPU_BASE_ADDR + RAW_SPU_OFFSET * index +
// RAW_SPU_PROB_OFFSET`, which is what `spu_thread::read_reg` subtracts
// (`RawSPUThread.cpp:41`). They are *not* offsets from the slot base: the first
// 0x40000 of a slot is the local store, and `RAW_SPU_PROB_OFFSET` is exactly
// `SPU_LS_SIZE`. Confusing the two is the easy mistake here, and it is why the
// subtraction lives in one place with a name.
namespace reg {

// MFC proxy command registers, written field-by-field and committed by reading
// `kMfcCmdStatus`.
inline constexpr std::uint32_t kMfcLsa = 0x3004;
inline constexpr std::uint32_t kMfcEah = 0x3008;
inline constexpr std::uint32_t kMfcEal = 0x300C;
inline constexpr std::uint32_t kMfcSizeTag = 0x3010;
inline constexpr std::uint32_t kMfcClassCmd = 0x3014;
inline constexpr std::uint32_t kMfcCmdStatus = 0x3014; // same address, read side
inline constexpr std::uint32_t kMfcQStatus = 0x3104;

// Proxy query registers.
inline constexpr std::uint32_t kPrxyQueryType = 0x3204;
inline constexpr std::uint32_t kPrxyQueryMask = 0x321C;
inline constexpr std::uint32_t kPrxyTagStatus = 0x322C;

// Thread control and status.
inline constexpr std::uint32_t kSpuOutMbox = 0x4004;
inline constexpr std::uint32_t kSpuInMbox = 0x400C;
inline constexpr std::uint32_t kSpuMboxStatus = 0x4014;
inline constexpr std::uint32_t kSpuRunCntl = 0x401C;
inline constexpr std::uint32_t kSpuStatus = 0x4024;
inline constexpr std::uint32_t kSpuNpc = 0x4034;

// Signal-notification registers.
//
// These offsets are measured from `RAW_SPU_PROB_OFFSET`, not from the slot base,
// which is worth being explicit about because 0x1400C looks larger than the
// 0xC0000 of register space a 1 MiB slot has and invites the wrong conclusion.
// Adding `RAW_SPU_PROB_OFFSET` back puts them at 0x5400C and 0x5C00C, both
// inside slot 0.
inline constexpr std::uint32_t kSpuRdSigNotify1 = 0x1400C;
inline constexpr std::uint32_t kSpuRdSigNotify2 = 0x1C00C;

} // namespace reg

// MFC command values (RPCS3 `MFC.h:7-33`). Only the ones the MMIO commit path
// dispatches on are listed; the reference's `default:` arm handles the rest by
// reporting the offset as illegal, which `SpuControlRegisters` reproduces.
namespace mfc {

inline constexpr std::uint32_t PUT = 0x20;
inline constexpr std::uint32_t PUTB = 0x21;
inline constexpr std::uint32_t PUTF = 0x22;
inline constexpr std::uint32_t PUTS = 0x28;
inline constexpr std::uint32_t PUTBS = 0x29;
inline constexpr std::uint32_t PUTFS = 0x2A;
inline constexpr std::uint32_t PUTR = 0x30;
inline constexpr std::uint32_t PUTRB = 0x31;
inline constexpr std::uint32_t PUTRF = 0x32;
inline constexpr std::uint32_t GET = 0x40;
inline constexpr std::uint32_t GETB = 0x41;
inline constexpr std::uint32_t GETF = 0x42;
inline constexpr std::uint32_t GETS = 0x48;
inline constexpr std::uint32_t GETBS = 0x49;
inline constexpr std::uint32_t GETFS = 0x4A;
inline constexpr std::uint32_t BARRIER = 0xC0;
inline constexpr std::uint32_t EIEIO = 0xC8;
inline constexpr std::uint32_t SYNC = 0xCC;
inline constexpr std::uint32_t SNDSIG = 0xA0;
inline constexpr std::uint32_t SNDSIGB = 0xA1;
inline constexpr std::uint32_t SNDSIGF = 0xA2;
inline constexpr std::uint32_t SDCRT = 0x80;
inline constexpr std::uint32_t SDCRTST = 0x81;
inline constexpr std::uint32_t SDCRZ = 0x89;

// The barrier/fence/start bit masks (`MFC.h:25-28`) are deliberately *not*
// duplicated here: `mfccmd::` in `mfc.h` already carries them, and the proxy path
// needs all three to derive transfer direction the way `do_dma_transfer` does. A
// third copy of `0x08` is one more thing that can drift.

} // namespace mfc

// Values `MFC_CMDStatus_offs` reports back (`MFC.h:57-58`).
namespace mfcstatus {
inline constexpr std::uint32_t ENQUEUE_SUCCESSFUL = 0x00;
inline constexpr std::uint32_t SEQUENCE_ERROR = 0x01;
} // namespace mfcstatus

// The `SPU_Status_offs` bits (`kSpuStatusRunning`, `kSpuStatusStoppedByHalt`, ...) and
// the `SPU_RunCntl_offs` request values live in `state.h`, next to the fields they
// describe. They are execution state that the run loops publish, not decode-table
// entries, and `interpreter.cpp` needs them without pulling in this header.

// The PPU-visible control registers of one SPU thread, as an MMIO device.
//
// `MmioDevice::read_reg`/`write_reg` receive the *effective address*, matching the
// reference signature, so this class owns turning an address into a register
// offset. It takes the slot `index` because the reference derives the offset from
// `RAW_SPU_BASE_ADDR + RAW_SPU_OFFSET * index + RAW_SPU_PROB_OFFSET`
// (`RawSPUThread.cpp:41`) rather than masking, and the difference is observable:
// an address in a slot other than `index` is not a register of this SPU at all.
//
// Borrows the state; the device is not the owner. `SpuState` outlives any
// particular mapping, and one SPU can be reached from more than one view.
//
// Every offset the reference does not implement returns false, which
// `MemorySpace` reports as `unknown_register` and the PPU turns into a thread
// halt. That is the point: the reference throws
// `"Invalid RawSPU MMIO offset"` in the same situation, and a control register
// that silently reads as zero is the failure this whole path exists to avoid.
class SpuControlRegisters final : public memory::MmioDevice
{
public:
	SpuControlRegisters(SpuState& state, std::uint32_t index) noexcept
		: state_(&state), index_(index)
	{
	}

	bool read_reg(std::uint32_t ea, std::uint32_t& out) override;
	bool write_reg(std::uint32_t ea, std::uint32_t value) override;

	// The address of a register in this device's slot. The inverse of
	// `offset_of`, and public because tests and the PPU-side loader both need to
	// name an address rather than an offset.
	std::uint32_t ea_of(std::uint32_t offset) const noexcept;

	// The register offset for `ea`, or false if `ea` is not in this device's
	// register space at all -- wrong slot, or below `RAW_SPU_PROB_OFFSET`, which is
	// the local store and never reaches here.
	bool offset_of(std::uint32_t ea, std::uint32_t& offset) const noexcept;

	std::uint32_t index() const noexcept
	{
		return index_;
	}

private:
	// Handles the commit side of `MFC_CMDStatus_offs`, shared by nothing else.
	bool commit_mfc_command(std::uint32_t& out);

	SpuState* state_;
	std::uint32_t index_;
};

} // namespace cellforge::spu
