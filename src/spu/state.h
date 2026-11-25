#pragma once

#include "../debug/trace.h"
#include "local_store.h"
#include "spu_types.h"

#include <array>

namespace cellforge::memory {
class MemorySpace;
}

namespace cellforge::spu {

// `SPU_Status_offs` bits (`SPUThread.h:127-133`; the reference's own comment calls
// the set "not accurate", and it is reproduced rather than corrected).
//
// These live here rather than in `mmio.h` because they describe execution state that
// the run loops publish, not just values a register read returns. `mmio.h` is the
// decode table; this is the state.
inline constexpr u32 kSpuStatusStopped = 0x0;
inline constexpr u32 kSpuStatusRunning = 0x1;
inline constexpr u32 kSpuStatusStoppedByStop = 0x2;
inline constexpr u32 kSpuStatusStoppedByHalt = 0x4;
inline constexpr u32 kSpuStatusWaitingForChannel = 0x8;
inline constexpr u32 kSpuStatusSingleStep = 0x10;
inline constexpr u32 kSpuStatusIsIsolated = 0x80;

namespace int2 {
inline constexpr u64 kMailbox = 1ull << 0;
inline constexpr u64 kStopAndSignal = 1ull << 1;
inline constexpr u64 kHaltOrStep = 1ull << 2;
inline constexpr u64 kTagGroupCompletion = 1ull << 3;
inline constexpr u64 kInMailboxThreshold = 1ull << 4;
}

enum class SpuChannelWaitKind
{
	None,
	InMailbox,
	OutMailbox,
	OutIntrMailbox,
	SigNotify1,
	SigNotify2,
	TagStat,
	EventStat,
	ListStall,
	AtomicStat,
	MfcCmd,
};

// `SPU_RunCntl_offs` request values (`SPUThread.h:121-122`).
inline constexpr u32 kRunCntlStopRequest = 0;
inline constexpr u32 kRunCntlRunRequest = 1;

// Floating-point exception flag bits (SPU FPSCR), same values as RPCS3.
namespace fpflag {
inline constexpr u32 SDIFF = 1 << 0;
inline constexpr u32 SUNF = 1 << 1;
inline constexpr u32 SOVF = 1 << 2;
inline constexpr u32 DINX = 1 << 11;
inline constexpr u32 DINV = 1 << 10;
inline constexpr u32 DNAN = 1 << 9;
inline constexpr u32 DUNF = 1 << 12;
inline constexpr u32 DOVF = 1 << 13;
inline constexpr u32 DDENORM = 1 << 8;
} // namespace fpflag

// SPU event mask/status bits (MFC, same values as RPCS3 MFC.h).
namespace spevent {
inline constexpr u32 DMA_TAG_STATUS_UPDATE = 0x00000001;
inline constexpr u32 DMA_CMD_STALL_NOTIFY = 0x00000002;
inline constexpr u32 DMA_QUEUE_VACANCY = 0x00000008;
inline constexpr u32 SPU_MAILBOX_WRITTEN = 0x00000010;
inline constexpr u32 DECREMENTER = 0x00000020;
inline constexpr u32 PU_INT_MAILBOX_AVAIL = 0x00000040;
inline constexpr u32 PU_MAILBOX_AVAIL = 0x00000080;
inline constexpr u32 SIGNAL_2 = 0x00000100;
inline constexpr u32 SIGNAL_1 = 0x00000200;
inline constexpr u32 LLR_LOST = 0x00000400;
inline constexpr u32 PRIV_ATTN = 0x00000800;
inline constexpr u32 MULTISOURCE_SYNC = 0x00001000;
inline constexpr u32 IMPLEMENTED = LLR_LOST | DECREMENTER | DMA_CMD_STALL_NOTIFY | SIGNAL_1 | SIGNAL_2;
inline constexpr u32 INTR_IMPLEMENTED = DMA_CMD_STALL_NOTIFY;
inline constexpr u32 INTR_BUSY_CHECK = IMPLEMENTED & ~INTR_IMPLEMENTED;
} // namespace spevent

// A DMA transfer/list command (mirrors RPCS3 `spu_mfc_cmd`).
struct MfcCommand
{
	u8 cmd = 0;
	u8 tag = 0;
	u16 size = 0;
	u32 lsa = 0;
	u32 eal = 0;
	u32 eah = 0;
};

struct MfcListStall
{
	bool active = false;
	bool resumed = false;
	bool barrier = false;
	MfcCommand cmd{};
	u32 ea = 0;
	u32 lsa = 0;
	u32 bytes_left = 0;
	u32 pending_before = 0;
};

struct MfcPendingCommand
{
	MfcCommand cmd{};
	u32 issue_pc = 0;
};

// MFC tag-update request values written to channel 23.
namespace mfctag {
inline constexpr u32 UPDATE_IMMEDIATE = 0;
inline constexpr u32 UPDATE_ANY = 1;
inline constexpr u32 UPDATE_ALL = 2;
} // namespace mfctag

// Atomic-status channel values (RPCS3 mfc_atomic_status).
namespace mfcatomic {
inline constexpr u32 PUTLLC_SUCCESS = 0;
inline constexpr u32 PUTLLC_FAILURE = 1;
inline constexpr u32 PUTLLUC_SUCCESS = 2;
inline constexpr u32 GETLLAR_SUCCESS = 4;
} // namespace mfcatomic

// SPU channel numbers (same values as RPCS3 spu_thread channel enum).
namespace spuch {
inline constexpr u32 EVENT_STAT = 0;   // R  event status, masked
inline constexpr u32 EVENT_MASK_W = 1; // W  event mask
inline constexpr u32 EVENT_ACK = 2;    // W  acknowledge events
inline constexpr u32 SIG_NOTIFY_1 = 3; // R  signal notification register 1
inline constexpr u32 SIG_NOTIFY_2 = 4; // R  signal notification register 2
inline constexpr u32 DEC_W = 7;        // W  decrementer
inline constexpr u32 DEC_R = 8;        // R  decrementer
inline constexpr u32 EVENT_MASK_R = 11;// R  event mask
inline constexpr u32 MFC_RD_TAG_MASK = 12;
inline constexpr u32 MACH_STAT = 13;   // R  SPU run status
inline constexpr u32 SRR0_W = 14;      // W  machine state save/restore register
inline constexpr u32 SRR0_R = 15;      // R  machine state save/restore register
inline constexpr u32 MFC_LSA = 16;     // W  local storage address
inline constexpr u32 MFC_EAH = 17;     // W  DMA effective address (high)
inline constexpr u32 MFC_EAL = 18;     // W  DMA effective address (low)
inline constexpr u32 MFC_SIZE = 19;    // W  DMA transfer size
inline constexpr u32 MFC_TAGID = 20;   // W  DMA tag
inline constexpr u32 MFC_CMD = 21;     // W  issue DMA command
inline constexpr u32 MFC_WR_TAG_MASK = 22; // W
inline constexpr u32 MFC_WR_TAG_UPDATE = 23; // W
inline constexpr u32 MFC_RD_TAG_STAT = 24; // R
inline constexpr u32 MFC_RD_LIST_STALL = 25; // R  DMA list stall-and-notify status
inline constexpr u32 MFC_WR_LIST_STALL_ACK = 26; // W
inline constexpr u32 MFC_RD_ATOMIC_STAT = 27; // R
inline constexpr u32 OUT_MAILBOX = 28; // W  outbound mailbox
inline constexpr u32 IN_MAILBOX = 29;  // R  inbound mailbox
inline constexpr u32 OUT_INTR_MAILBOX = 30; // W  outbound interrupt mailbox
inline constexpr u32 SPU_SET_BKMK_TAG = 69;
inline constexpr u32 SPU_PM_START_EV = 70;
inline constexpr u32 SPU_PM_STOP_EV = 71;
} // namespace spuch

// Holds the complete execution state of one SPU.
//
// Reference-implementation notes:
//  - `fpscr_flags[4]` holds the FPSCR status bits for single (per word) and
//    double (per slice 0/1) exceptions; the "latch" side of the FPSCR and the
//    exception-enable (RR) bits are not modeled yet (documented simplification,
//    roadmap rule: mark unimplemented hardware behaviour).
//  - `memory` must be attached (via `attach_memory`) before any MFC command is
//    issued; unattached commands fault the SPU.
struct SpuDmaCounters
{
	u64 get_bytes = 0;
	u64 put_bytes = 0;
	u64 zero_bytes = 0;
	u64 transfers = 0;
	u64 faults = 0;
};

struct SpuState
{
	LocalStore ls;
	std::array<VReg, 128> r{};
	u32 pc = 0;

	bool halted = false;
	bool illegal = false;
	bool halted_by_halt = false;
	u32 illegal_pc = 0;
	u32 signal_code = 0;

	bool interrupt_enabled = false;
	u32 srr0 = 0;

	// Backing main memory for DMA (set by the host / loader).
	memory::MemorySpace* memory = nullptr;

	// ---- SPU channels -----------------------------------------------------

	u32 event_status = 0; // latched events (cleared via WRCH EVENT_ACK)
	u32 event_mask = 0;

	// Whether a masked event is *pending*, which is what RCHCNT reports for
	// `SPU_RdEventStat` (`ch_events.count`, SPUThread.cpp:5367). It is set whenever a
	// masked event is latched -- by `set_event`, by an event-mask write (:6389), or
	// by an acknowledge (:6421) -- and cleared by *reading* `SPU_RdEventStat`
	// (:5294). It is deliberately not the popcount of the latched bits: the
	// reference leaves a latched event in `event_status` after it has been read, so a
	// read can return a bit while a following `rchcnt` reports zero.
	bool event_count = false;

	u32 sig_notify_1 = 0;
	bool sig_notify_1_ready = false;
	u32 sig_notify_2 = 0;
	bool sig_notify_2_ready = false;
	u64 snr_config = 0;

	// The SPU decrementer. The reference keeps a 32-bit value and a 64-bit timebase
	// stamp and reports `ch_dec_value - (now - start)` unless it is frozen
	// (`read_dec`, SPUThread.cpp:5245-5249). `dec_now` is the current timebase the
	// host injects (the kernel's virtual guest clock); it defaults to 0, so a bare
	// `SpuState` reads back exactly what was written. Freezing happens when a
	// `SPU_WrEventAck` acknowledges `SPU_EVENT_TM` while it is unmasked, and it
	// stores the remaining count (`:6428-6432`); `SPU_WrDec` unfreezes.
	u32 dec_value = 0;
	u64 dec_start_time = 0;
	u64 dec_now = 0;
	u64 dec_step_ns = 0;
	bool dec_frozen = false;
	bool dec_timebase_published = false;

	// The live decrementer count. The low 32 bits are `SPU_RdDec`; a nonzero high
	// word is the `SPU_EVENT_TM` underflow (`read_dec().second`, SPUThread.cpp:5274).
	u64 read_dec() const
	{
		return static_cast<u64>(dec_value) - (dec_frozen ? 0 : (dec_now - dec_start_time));
	}

	void reset_dec(u64 now, bool sync_tb = false)
	{
		dec_now = now;
		dec_start_time = now;
		dec_value = sync_tb ? ~static_cast<u32>(now) : 0u;
		dec_frozen = false;
		dec_timebase_published = true;
	}

	void advance_timebase(u64 steps = 1)
	{
		dec_now += dec_step_ns * steps;
	}

	void publish_timebase(u64 now)
	{
		if (!dec_timebase_published)
		{
			reset_dec(now);
			return;
		}
		dec_now = now > dec_now ? now : dec_now;
	}

	// MFC command parameter registers (WRCH #16..#21).
	MfcCommand mfc_param{};
	bool mfc_param_valid = false;

	u32 mfc_tag_mask = 0;
	u32 mfc_tag_update = mfctag::UPDATE_IMMEDIATE;
	u32 mfc_tag_completed = 0; // tags whose commands have finished
	u32 mfc_tag_stat = 0;      // value presented to MFC_RD_TAG_STAT
	bool mfc_tag_stat_valid = false;

	u32 mfc_atomic_stat = mfcatomic::PUTLLC_SUCCESS;
	bool mfc_atomic_stat_valid = false;

	// DMA list stall-and-notify state. `mfc_list_stalled` mirrors the reference's
	// `ch_stall_mask` (an active stall, cleared by `MFC_WrListStallAck`);
	// `mfc_stall_stat_valid` mirrors `ch_stall_stat`'s value-present count, which a
	// read of `MFC_RdListStallStat` consumes (`SPUThread.cpp:5520-5522`) even though
	// the stall itself stays active until the acknowledge.
	bool mfc_list_stalled = false;
	bool mfc_stall_stat_valid = false;
	u32 mfc_stall_stat = 0;
	u32 mfc_stall_ea = 0; // EA of the stalled list element (8-byte aligned)
	u32 mfc_stall_lsa = 0;
	u32 mfc_stall_bytes_left = 0;
	MfcCommand mfc_stall_cmd{};
	std::array<MfcListStall, 16> mfc_queue{};
	u32 mfc_size = 0;
	u32 mfc_stall_mask = 0;
	bool mfc_async_enabled = false;
	std::array<MfcPendingCommand, 16> mfc_pending{};
	u32 mfc_pending_head = 0;
	u32 mfc_pending_count = 0;

	// Mailboxes (SPU side).
	std::array<u32, 4> in_mbox{};
	u32 in_mbox_count = 0;
	std::array<u32, 4> out_mbox{};
	u32 out_mbox_count = 0;
	std::array<u32, 4> out_intr_mbox{};
	u32 out_intr_mbox_count = 0;

	// ---- RawSPU control registers (PPU-visible MMIO) ----------------------
	//
	// These are the registers a PPU reaches through the RawSPU window rather than
	// through SPU channels. They are kept apart from the channel state above
	// because the reference keeps them apart too: `status`/`npc` live in one atomic
	// pair that the *SPU thread* publishes (`SPUThread.cpp:1379-1391`, `:6497-6506`
	// and `:6960-6965`), while the mailboxes are channels the SPU pushes and pops.
	// `spu_run` is that publisher here.

	// `SPU_Status_offs`. Bit 0 is `SPU_STATUS_RUNNING` (`SPUThread.h:129`); the read
	// side of `SPU_NPC_offs` masks on it, so it has to be a real stored bit and not
	// a derived one.
	u32 status = 0;
	SpuChannelWaitKind channel_wait_kind = SpuChannelWaitKind::None;
	u64 int_mask[2] = {0, 0};
	u64 int_stat[2] = {0, 0};

	// `SPU_NPC_offs`. Reads back as 0 while `status` says RUNNING, so a guest that
	// polls NPC to wait for the SPU to stop sees zero rather than a stale address.
	u32 npc = 0;

	// `SPU_RunCntl_offs`. The reference stores the written value and acts on it
	// (SPUThread.h:756), reading it back verbatim.
	u32 run_ctrl = 0;

	// The stop flag a RunCntl stop leaves behind (`cpu_flag::stop`). The reference's
	// stop write sets it and then spins on `status` until the SPU thread clears
	// RUNNING via `cpu_return` (`RawSPUThread.cpp:385-405`); CellForge has no thread
	// to join, so `spu_try_stop` applies that transition synchronously in the write
	// and records here that the SPU is stopped.
	//
	// The flag stays set -- so `spu_run` will not auto-start the SPU on a later
	// scheduler slice -- until the next successful `spu_try_start` clears it
	// (`state -= cpu_flag::stop`, `RawSPUThread.cpp:28`), exactly as upstream.
	//
	// Held here rather than derived from `run_ctrl` because the reference does not
	// derive it either: a stop that arrives while the SPU is already stopped is
	// dropped.
	bool stop_requested = false;

	// `Prxy_QueryMask_offs` and, less obviously, `Prxy_TagStatus_offs`: the
	// reference returns this same field from both (RawSPUThread.cpp:192 and :244).
	// Reproduced rather than corrected -- it is observable, and "fixing" it would
	// be a divergence.
	u32 mfc_prxy_mask = 0;

	// `mfc_prxy_cmd`: the command the PPU assembles field-by-field through the
	// window and then commits by reading `MFC_CMDStatus_offs`. Distinct from
	// `mfc_param`, which is the channel-16..21 path.
	MfcCommand mfc_prxy_cmd{};

	// Which of the five command fields have been written since the last commit.
	// Bit order is the reference's bitfield layout (SPUThread.h:700-709): a read of
	// `MFC_CMDStatus_offs` only commits the command when all five are set, and
	// reports a sequence error otherwise. This is the whole reason the PPU has to
	// write all five registers before it can ask what happened.
	//
	//   bit 0 lsa   bit 1 eal   bit 2 eah   bit 3 tag_size   bit 4 cmd
	u8 mfc_prxy_write_state = 0;
	bool halted_by_stop = false;

	debug::TraceRecorder* trace = nullptr;
	u32 trace_slot = 0;
	bool memory_fault = false;
	SpuDmaCounters dma_counters;

	// Note on `status`/`npc`: the reference publishes these from the SPU thread, and
	// reads `SPU_NPC_offs` as zero while `SPU_STATUS_RUNNING` is set. `spu_run` is
	// that publisher here -- it sets RUNNING for the duration of the batch and clears
	// it with the matching `STOPPED_BY_*` bit and a published NPC when the run ends.
	// `SpuControlRegisters` writes them too, through `spu_try_start`/`spu_try_stop`.
	// What is still absent is a *scheduler*: `spu_run` is a batch stepper, so an SPU
	// only makes progress when something calls it, and a guest cannot observe RUNNING
	// from between two instructions the way it could against a real SPU thread.

	void attach_memory(memory::MemorySpace* mem)
	{
		memory = mem;
	}

	void set_channel_wait(SpuChannelWaitKind kind)
	{
		status |= kSpuStatusWaitingForChannel;
		channel_wait_kind = kind;
		trace_spu("channel-wait", channel_wait_channel(kind), static_cast<u32>(kind), 0);
	}

	void clear_channel_wait(SpuChannelWaitKind kind)
	{
		if (channel_wait_kind == kind)
		{
			trace_spu("channel-wake", channel_wait_channel(kind), static_cast<u32>(kind), 1);
			clear_channel_wait();
		}
	}

	void clear_channel_wait()
	{
		status &= ~kSpuStatusWaitingForChannel;
		channel_wait_kind = SpuChannelWaitKind::None;
	}

	bool channel_waiting() const
	{
		return (status & kSpuStatusWaitingForChannel) != 0;
	}

	bool channel_waiting(SpuChannelWaitKind kind) const
	{
		return channel_waiting() && channel_wait_kind == kind;
	}

	u32 channel_wait_channel(SpuChannelWaitKind kind) const
	{
		switch (kind)
		{
		case SpuChannelWaitKind::InMailbox: return spuch::IN_MAILBOX;
		case SpuChannelWaitKind::OutMailbox: return spuch::OUT_MAILBOX;
		case SpuChannelWaitKind::OutIntrMailbox: return spuch::OUT_INTR_MAILBOX;
		case SpuChannelWaitKind::SigNotify1: return spuch::SIG_NOTIFY_1;
		case SpuChannelWaitKind::SigNotify2: return spuch::SIG_NOTIFY_2;
		case SpuChannelWaitKind::TagStat: return spuch::MFC_RD_TAG_STAT;
		case SpuChannelWaitKind::EventStat: return spuch::EVENT_STAT;
		case SpuChannelWaitKind::ListStall: return spuch::MFC_RD_LIST_STALL;
		case SpuChannelWaitKind::AtomicStat: return spuch::MFC_RD_ATOMIC_STAT;
		case SpuChannelWaitKind::MfcCmd: return spuch::MFC_CMD;
		default: return 0;
		}
	}

	void trace_spu(const char* detail, u32 b, u32 c, u32 d) const
	{
		if (trace != nullptr)
		{
			trace->record(debug::Stream::Spu, pc, b, c, d, detail);
		}
	}

	void set_class_int_stat(u32 slot, u64 bits)
	{
		if (slot < 2)
		{
			int_stat[slot] |= bits & int_mask[slot];
		}
	}

	void clear_class_int_stat(u32 slot, u64 bits)
	{
		if (slot < 2)
		{
			int_stat[slot] &= ~bits;
		}
	}

	// Host (PPU-side) mailbox access. The SPU reads the inbound mailbox and
	// writes the outbound ones; these helpers push/pop from the opposite side.
	bool push_in_mailbox(u32 value)
	{
		if (in_mbox_count == in_mbox.size())
		{
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 0, value, trace_slot, 0, "drop");
			}
			return false;
		}
		in_mbox[in_mbox_count++] = value;
		clear_channel_wait(SpuChannelWaitKind::InMailbox);
		if (trace != nullptr)
		{
			trace->record(debug::Stream::Mailbox, 0, value, trace_slot, 1, "push");
		}
		return true;
	}

	// Outbound mailboxes hold *one* value, not four. The SPU pushes through
	// channels 27/28 and the PPU pops through `SPU_Out_MBox_offs`, and a second
	// push while a value is unread is dropped rather than queued -- so the count is
	// always 0 or 1. Both return false when the value was dropped, which is the
	// condition the channel write uses to decide whether to raise an event.
	bool push_out_mailbox(u32 value)
	{
		if (out_mbox_count != 0)
		{
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 1, value, trace_slot, 0, "drop");
			}
			return false;
		}
		out_mbox[0] = value;
		out_mbox_count = 1;
		if (trace != nullptr)
		{
			trace->record(debug::Stream::Mailbox, 1, value, trace_slot, 1, "push");
		}
		return true;
	}

	bool push_out_intr_mailbox(u32 value)
	{
		if (out_intr_mbox_count != 0)
		{
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 2, value, trace_slot, 0, "drop");
			}
			return false;
		}
		out_intr_mbox[0] = value;
		out_intr_mbox_count = 1;
		set_class_int_stat(1, int2::kMailbox);
		if (trace != nullptr)
		{
			trace->record(debug::Stream::Mailbox, 2, value, trace_slot, 1, "push");
		}
		return true;
	}

	bool pop_out_mailbox(u32& value)
	{
		if (out_mbox_count == 0)
		{
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 3, 0, trace_slot, 0, "empty");
			}
			return false;
		}
		value = out_mbox[0];
		for (u32 i = 1; i < out_mbox_count; i++)
		{
			out_mbox[i - 1] = out_mbox[i];
		}
		out_mbox_count--;
		if (trace != nullptr)
		{
			trace->record(debug::Stream::Mailbox, 3, value, trace_slot, 1, "pop");
		}
		if (channel_waiting(SpuChannelWaitKind::OutMailbox))
		{
			clear_channel_wait();
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 1, value, trace_slot, 1, "wake");
			}
		}
		return true;
	}

	bool pop_out_intr_mailbox(u32& value)
	{
		if (out_intr_mbox_count == 0)
		{
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 4, 0, trace_slot, 0, "empty");
			}
			return false;
		}
		value = out_intr_mbox[0];
		for (u32 i = 1; i < out_intr_mbox_count; i++)
		{
			out_intr_mbox[i - 1] = out_intr_mbox[i];
		}
		out_intr_mbox_count--;
		if (trace != nullptr)
		{
			trace->record(debug::Stream::Mailbox, 4, value, trace_slot, 1, "pop");
		}
		if (channel_waiting(SpuChannelWaitKind::OutIntrMailbox))
		{
			clear_channel_wait();
			if (trace != nullptr)
			{
				trace->record(debug::Stream::Mailbox, 2, value, trace_slot, 1, "wake");
			}
		}
		return true;
	}

	// Delivers a word to a signal-notification register and raises the matching SPU
	// event when the register *becomes* ready. The reference has a single `push_snr`
	// shared by the SPU's SNDSIG command and a PPU write to `SPU_RdSigNotify1/2`
	// (`SPUThread.cpp:2002`), and it raises `SPU_EVENT_S1`/`S2` only when the push
	// increased the channel count (`:2020-2022`). A rewrite while a word is still
	// pending overwrites the value but leaves the count at one, so it raises no
	// second event. Both push sites go through here for that reason.
	void set_signal_notify(bool second, u32 value)
	{
		const bool to_or = ((snr_config >> (second ? 1u : 0u)) & 1u) != 0;
		if (second)
		{
			const bool wake = channel_waiting(SpuChannelWaitKind::SigNotify2);
			const bool was_ready = sig_notify_2_ready;
			if (!was_ready)
			{
				set_event(spevent::SIGNAL_2);
			}
			sig_notify_2 = to_or && was_ready ? (sig_notify_2 | value) : value;
			sig_notify_2_ready = true;
			if (wake)
			{
				clear_channel_wait(SpuChannelWaitKind::SigNotify2);
				if (trace != nullptr)
				{
					trace->record(debug::Stream::Mailbox, 7, sig_notify_2, trace_slot, 1, "wake");
				}
			}
		}
		else
		{
			const bool wake = channel_waiting(SpuChannelWaitKind::SigNotify1);
			const bool was_ready = sig_notify_1_ready;
			if (!was_ready)
			{
				set_event(spevent::SIGNAL_1);
			}
			sig_notify_1 = to_or && was_ready ? (sig_notify_1 | value) : value;
			sig_notify_1_ready = true;
			if (wake)
			{
				clear_channel_wait(SpuChannelWaitKind::SigNotify1);
				if (trace != nullptr)
				{
					trace->record(debug::Stream::Mailbox, 6, sig_notify_1, trace_slot, 1, "wake");
				}
			}
		}
	}

	// Latches `bit` in the event status and, when the mask admits it, flags the event
	// as pending for `rchcnt` (`set_events`, SPUThread.cpp:5307-5325). Every site that
	// raises an event goes through here so the pending flag cannot be forgotten.
	void set_event(u32 bit)
	{
		event_status |= bit;
		if (event_mask & bit & spevent::IMPLEMENTED)
		{
			event_count = true;
			clear_channel_wait(SpuChannelWaitKind::EventStat);
		}
		trace_spu("event-set", bit, event_mask, event_count ? 1u : 0u);
	}

	// Re-evaluates the pending flag after the mask or the latched status changes. An
	// event-mask write or an acknowledge raises the flag again if a masked event is
	// still latched (`SPUThread.cpp:6387-6391`, `:6419-6421`); neither can clear it,
	// which is why this only ever sets.
	void refresh_event_count()
	{
		if (event_status & event_mask & spevent::IMPLEMENTED)
		{
			event_count = true;
			clear_channel_wait(SpuChannelWaitKind::EventStat);
			trace_spu("event-ready", event_status, event_mask, 1u);
		}
	}

	void clear()
	{
		ls.clear();
		for (auto& reg : r)
		{
			reg.clear();
		}
		pc = 0;
		halted = false;
		halted_by_halt = false;
		halted_by_stop = false;
		illegal = false;
		illegal_pc = 0;
		signal_code = 0;
		interrupt_enabled = false;
		srr0 = 0;
		int_mask[0] = 0;
		int_mask[1] = 0;
		int_stat[0] = 0;
		int_stat[1] = 0;
		event_status = 0;
		event_mask = 0;
		event_count = false;
		sig_notify_1 = 0;
		sig_notify_1_ready = false;
		sig_notify_2 = 0;
		sig_notify_2_ready = false;
		snr_config = 0;
		dec_value = 0;
		dec_start_time = 0;
		dec_now = 0;
		dec_step_ns = 0;
		dec_frozen = false;
		dec_timebase_published = false;
		mfc_param = {};
		mfc_param_valid = false;
		mfc_tag_mask = 0;
		mfc_tag_update = mfctag::UPDATE_IMMEDIATE;
		mfc_tag_completed = 0;
		mfc_tag_stat = 0;
		mfc_tag_stat_valid = false;
		mfc_atomic_stat = mfcatomic::PUTLLC_SUCCESS;
		mfc_atomic_stat_valid = false;
		mfc_list_stalled = false;
		mfc_stall_stat_valid = false;
		mfc_stall_stat = 0;
		mfc_stall_ea = 0;
		mfc_stall_lsa = 0;
		mfc_stall_bytes_left = 0;
		mfc_stall_cmd = {};
		mfc_queue.fill({});
		mfc_size = 0;
		mfc_stall_mask = 0;
		mfc_async_enabled = false;
		mfc_pending.fill({});
		mfc_pending_head = 0;
		mfc_pending_count = 0;
		in_mbox.fill(0);
		in_mbox_count = 0;
		out_mbox.fill(0);
		out_mbox_count = 0;
		out_intr_mbox.fill(0);
		out_intr_mbox_count = 0;
		status = 0;
		npc = 0;
run_ctrl = 0;
		stop_requested = false;
		memory_fault = false;
		mfc_prxy_mask = 0;
		mfc_prxy_cmd = {};
		mfc_prxy_write_state = 0;
	}
};

} // namespace cellforge::spu