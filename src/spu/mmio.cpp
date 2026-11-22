#include "mmio.h"

#include "interpreter.h"
#include "mfc.h"
#include "state.h"

namespace cellforge::spu {

namespace {

using memory::kRawSpuBase;
using memory::kRawSpuOffset;
using memory::kSpuLsSize;

// `RAW_SPU_PROB_OFFSET` (`SPUThread.h:177`). Registers begin here within a slot,
// immediately after the local store, which is why it equals `SPU_LS_SIZE`.
constexpr std::uint32_t kProbOffset = 0x00040000;

// The bit each command field sets in `SpuState::mfc_prxy_write_state`. Order is
// the reference's bitfield layout (`SPUThread.h:700-709`).
constexpr std::uint8_t kWroteLsa = 1u << 0;
constexpr std::uint8_t kWroteEal = 1u << 1;
constexpr std::uint8_t kWroteEah = 1u << 2;
constexpr std::uint8_t kWroteSizeTag = 1u << 3;
constexpr std::uint8_t kWroteCmd = 1u << 4;
constexpr std::uint8_t kAllFields = 0x1F;

// `SPU_NPC_offs` masks writes with this (`RawSPUThread.cpp:416`). Two bits clear:
// the low bit because an SPU entry point is halfword-aligned in practice, and
// bit 18 because the SPU's own image cannot extend past it. Reproduced as-is; the
// mask is the reference's, not a judgement about alignment.
constexpr std::uint32_t kNpcWriteMask = 0x3FFFD;

// `MFC_QStatus_offs` is a constant in the reference (`RawSPUThread.cpp:186`):
// the queue-empty flag plus a literal 8. Not derived from any queue we model.
constexpr std::uint32_t kQStatus = 0x80000000u | 8u;

// `Prxy_QueryType_offs` accepts 0..2 (`RawSPUThread.cpp:346`); anything larger is
// reported as an illegal offset rather than clamped.
constexpr std::uint32_t kQueryTypeMax = 2;

// The number of mailbox slots, which is what makes `SPU_MBox_Status` a count of
// *free* inbound slots rather than a count of used ones.
constexpr std::uint32_t kMboxSlots = 4;

} // namespace

std::uint32_t SpuControlRegisters::ea_of(std::uint32_t offset) const noexcept
{
	// 64-bit arithmetic. `kRawSpuBase + kRawSpuOffset * index_ + offset` overflows
	// u32 arithmetic for the signal-notification registers at a high index, and
	// `0x1400C` already exceeds the 0xC0000 of register space a 1 MiB slot has --
	// see `offset_of`, which is where that gets dealt with.
	return static_cast<std::uint32_t>(static_cast<std::uint64_t>(kRawSpuBase) +
	                                  static_cast<std::uint64_t>(kRawSpuOffset) * index_ +
	                                  kProbOffset + offset);
}

bool SpuControlRegisters::offset_of(std::uint32_t ea, std::uint32_t& offset) const noexcept
{
	if (ea < kRawSpuBase)
	{
		return false;
	}

	// The reference subtracts rather than masking (`RawSPUThread.cpp:41`), so an
	// address in a different slot yields a huge offset and falls through to
	// "unknown/illegal". That is reproduced by rejecting it explicitly instead of
	// wrapping: the caller is left with the same verdict, reached honestly.
	const std::uint64_t slot_base =
		static_cast<std::uint64_t>(kRawSpuBase) + static_cast<std::uint64_t>(kRawSpuOffset) * index_;
	if (ea < slot_base)
	{
		return false;
	}
	const std::uint64_t relative = static_cast<std::uint64_t>(ea) - slot_base;
	if (relative < kProbOffset)
	{
		// The local store. `MemorySpace` keeps it out of the dispatch path already;
		// this is the belt to that braces, and it matters because the register
		// offsets below are small, so an unmasked local-store address would alias
		// onto a real register.
		return false;
	}
	if (relative >= kRawSpuOffset)
	{
		// Past this SPU's 1 MiB slot, i.e. a register belonging to the next one.
		//
		// This bound is safe even though two offsets look like they might break it.
		// `SPU_RdSigNotify1_offs` is 0x1400C and `SPU_RdSigNotify2_offs` is 0x1C00C,
		// both larger than the 0xC0000 of register space in a slot -- but the offsets
		// are measured from `RAW_SPU_PROB_OFFSET`, not from the slot base, so those
		// registers land at 0x5400C and 0x5C00C and are comfortably inside slot 0.
		// An earlier draft of this comment claimed otherwise and read the offsets as
		// slot-relative; a test caught it, and the bound could then be added. Note the
		// reference does *not* bound the subtraction, so a cross-slot address there
		// produces a large offset and is rejected by the register switch instead.
		// Same verdict, reached before the switch and without wrapping.
		return false;
	}
	offset = static_cast<std::uint32_t>(relative - kProbOffset);
	return true;
}

bool SpuControlRegisters::read_reg(std::uint32_t ea, std::uint32_t& out)
{
	std::uint32_t offset = 0;
	if (!offset_of(ea, offset))
	{
		return false;
	}

	switch (offset)
	{
	case reg::kMfcCmdStatus:
		return commit_mfc_command(out);

	case reg::kMfcQStatus:
		out = kQStatus;
		return true;

	case reg::kPrxyQueryMask:
		// `Prxy_TagStatus_offs` returns this same field (`RawSPUThread.cpp:244`).
		// Two register names, one field, upstream; reproduced rather than corrected.
		out = state_->mfc_prxy_mask;
		return true;

	case reg::kPrxyQueryType:
		// Always zero: the reference answers a type query with "no query in
		// progress" (`RawSPUThread.cpp:196-200`) because tag-group tracking is not
		// implemented there either.
		out = 0;
		return true;

	case reg::kSpuOutMbox:
		// Pops, and yields zero when empty -- `atomic_queue::pop()` on an empty
		// queue returns a default-constructed value. The count side of this is
		// `kSpuOutMbox_count`, which is why an empty read is not an error.
		out = 0;
		state_->pop_out_mailbox(out);
		return true;

	case reg::kSpuMboxStatus:
		// Byte 0 is the outbound count, byte 1 the number of *free* inbound slots
		// (`4 - count`, `RawSPUThread.cpp:229`), byte 2 the interrupt mailbox count.
		out = (state_->out_mbox_count & 0xFFu) |
		      (((kMboxSlots - state_->in_mbox_count) & 0xFFu) << 8) |
		      ((state_->out_intr_mbox_count & 0xFFu) << 16);
		return true;

	case reg::kSpuStatus:
		out = state_->status;
		return true;

	case reg::kPrxyTagStatus:
		out = state_->mfc_prxy_mask;
		return true;

	case reg::kSpuNpc:
		// Zero while RUNNING (`RawSPUThread.cpp:251`), so a guest polling NPC to
		// wait for the SPU to stop cannot latch a stale address.
		out = (state_->status & kSpuStatusRunning) ? 0u : state_->npc;
		return true;

	case reg::kSpuRunCntl:
		out = state_->run_ctrl;
		return true;

	default:
		return false;
	}
}

bool SpuControlRegisters::write_reg(std::uint32_t ea, std::uint32_t value)
{
	std::uint32_t offset = 0;
	if (!offset_of(ea, offset))
	{
		return false;
	}

	switch (offset)
	{
	case reg::kMfcLsa:
		state_->mfc_prxy_cmd.lsa = value & (kSpuLsSize - 1);
		state_->mfc_prxy_write_state |= kWroteLsa;
		return true;

	case reg::kMfcEah:
		state_->mfc_prxy_cmd.eah = value;
		state_->mfc_prxy_write_state |= kWroteEah;
		return true;

	case reg::kMfcEal:
		state_->mfc_prxy_cmd.eal = value;
		state_->mfc_prxy_write_state |= kWroteEal;
		return true;

	case reg::kMfcSizeTag:
		state_->mfc_prxy_cmd.tag = static_cast<std::uint8_t>(value & 0x1F);
		state_->mfc_prxy_cmd.size = static_cast<std::uint16_t>((value >> 16) & 0x7FFF);
		state_->mfc_prxy_write_state |= kWroteSizeTag;
		return true;

	case reg::kMfcClassCmd:
		state_->mfc_prxy_cmd.cmd = static_cast<std::uint8_t>(value & 0xFF);
		state_->mfc_prxy_write_state |= kWroteCmd;
		return true;

	case reg::kPrxyQueryType:
		// Out of range is an illegal offset, not a clamp (`RawSPUThread.cpp:346`).
		if (value > kQueryTypeMax)
		{
			return false;
		}
		// A non-zero type would set an interrupt status bit in the reference. Not
		// modelled, so there is nothing to do -- but the value is still accepted,
		// because upstream accepts it too.
		return true;

	case reg::kPrxyQueryMask:
		state_->mfc_prxy_mask = value;
		return true;

	case reg::kSpuInMbox:
		if (state_->push_in_mailbox(value))
		{
			if (state_->trace != nullptr)
			{
				state_->trace->record(debug::Stream::Mailbox, 0, value, state_->trace_slot, 1,
				                      "wake");
			}
		}
		return true;

	case reg::kSpuRunCntl:
		state_->run_ctrl = value;
		// Only 0 and 1 are requests; anything else falls through to the illegal
		// arm upstream *after* `run_ctrl` has already been stored
		// (`RawSPUThread.cpp:379-409`). Stored-then-rejected is reproduced.
		if (value == kRunCntlRunRequest)
		{
			spu_try_start(*state_);
			return true;
		}
		if (value == kRunCntlStopRequest)
		{
			// Upstream this spins until the SPU clears RUNNING, so the write does not
			// return until the thread has stopped (`RawSPUThread.cpp:394-404`). There
			// is no thread to join, so `spu_try_stop` applies the same transition in
			// the write: clear RUNNING, publish the NPC, and leave the stop flag set
			// so the next scheduler slice does not restart the SPU.
			spu_try_stop(*state_);
			return true;
		}
		return false;

	case reg::kSpuNpc:
		// Ignored while RUNNING, and not an error when ignored.
		if (!(state_->status & kSpuStatusRunning))
		{
			state_->npc = value & kNpcWriteMask;
		}
		return true;

	case reg::kSpuRdSigNotify1:
		state_->set_signal_notify(false, value);
		return true;

	case reg::kSpuRdSigNotify2:
		state_->set_signal_notify(true, value);
		return true;

	default:
		return false;
	}
}

bool SpuControlRegisters::commit_mfc_command(std::uint32_t& out)
{
	// All five fields must be written before the command is committed
	// (`RawSPUThread.cpp:108`). Reading the status register *is* the commit, so
	// this is where a PPU-written command takes effect -- and where a partial write
	// is caught. Note the reference does not clear the write-state mask on the
	// sequence-error path, so a half-written command stays half-written.
	if (state_->mfc_prxy_write_state != kAllFields)
	{
		out = mfcstatus::SEQUENCE_ERROR;
		return true;
	}

	const MfcCommand cmd = state_->mfc_prxy_cmd;
	state_->mfc_prxy_write_state = 0;
	if (state_->trace != nullptr)
	{
		state_->trace->record(debug::Stream::Dma, cmd.cmd, cmd.eal, cmd.lsa, cmd.size,
		                      "proxy");
	}

	switch (cmd.cmd)
	{
	case mfc::SDCRT:
	case mfc::SDCRTST:
		out = mfcstatus::ENQUEUE_SUCCESSFUL;
		return true;

	case mfc::SNDSIG:
	case mfc::SNDSIGB:
	case mfc::SNDSIGF:
		if (cmd.size != 4)
		{
			return false;
		}
		if (cmd.eal == ea_of(reg::kSpuRdSigNotify1) || cmd.eal == ea_of(reg::kSpuRdSigNotify2))
		{
			const bool second = cmd.eal == ea_of(reg::kSpuRdSigNotify2);
			state_->set_signal_notify(second, state_->ls.read_word(cmd.lsa));
		}
		else
		{
			spu_dma_transfer(*state_, false, cmd.lsa, cmd.eal, cmd.size);
		}
		if (cmd.cmd & mfccmd::START_MASK)
		{
			spu_try_start(*state_);
		}
		out = mfcstatus::ENQUEUE_SUCCESSFUL;
		return true;

	case mfc::PUT:
	case mfc::PUTB:
	case mfc::PUTF:
	case mfc::PUTS:
	case mfc::PUTBS:
	case mfc::PUTFS:
	case mfc::PUTR:
	case mfc::PUTRB:
	case mfc::PUTRF:
	case mfc::GET:
	case mfc::GETB:
	case mfc::GETF:
	case mfc::GETS:
	case mfc::GETBS:
	case mfc::GETFS:
	case mfc::SDCRZ:
		// `do_dma_transfer` decides direction by masking the barrier/fence/start bits
		// off the command byte and comparing against `MFC_GET_CMD`
		// (`SPUThread.cpp:2044`) -- the same masking `classify` does for the channel
		// path, but as a boolean because `do_dma_transfer` wants one flag. Deriving it
		// any other way would misread the command bytes that carry those bits, which is
		// why the masks are stripped here rather than compared for equality.
		//
		// Note this is *not* `cmd.eah << 32 | cmd.eal`: `do_dma_transfer` uses
		// `args.eal` alone (`SPUThread.cpp:2046`), so a 64-bit EA assembled from both
		// fields would be a divergence from the reference rather than a completion of
		// it.
		if (cmd.size != 0)
		{
			const bool is_get = (cmd.cmd & ~(mfccmd::BARRIER_MASK | mfccmd::FENCE_MASK |
			                                mfccmd::START_MASK)) == mfccmd::GET;
			if (cmd.cmd == mfc::SDCRZ)
			{
				// SDCRZ substitutes a static zero buffer for the transfer source
				// (`SPUThread.cpp:2144`), so it writes zeros and never reads the local
				// store -- not even the `lsa` it carries.
				spu_dma_zero(*state_, cmd.eal, cmd.size);
			}
			else
			{
				spu_dma_transfer(*state_, is_get, cmd.lsa, cmd.eal, cmd.size);
			}
		}

		// `MFC_START_MASK` calls `try_start` here, after the transfer and after the
		// push_snr a notification command would do (`RawSPUThread.cpp:162-165`).
		if (cmd.cmd & mfccmd::START_MASK)
		{
			spu_try_start(*state_);
		}

		// A failed transfer is *not* reported here. The reference ignores the return of
		// `do_dma_transfer` and answers `ENQUEUE_SUCCESSFUL` regardless; a bounds
		// violation faults the SPU through `fault()`, which is the observable part.
		out = mfcstatus::ENQUEUE_SUCCESSFUL;
		return true;

	case mfc::BARRIER:
	case mfc::EIEIO:
	case mfc::SYNC:
		out = mfcstatus::ENQUEUE_SUCCESSFUL;
		return true;

	default:
		// `MFC_START_MASK` is checked for the transfer group above; a command that
		// is only the start bit (0x08) is not a command and is rejected, as it is
		// upstream.
		return false;
	}
}

} // namespace cellforge::spu
