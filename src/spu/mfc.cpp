#include "mfc.h"

#include "memory_space.h"

#include <cstdio>
#include <cstring>
#include <limits>

namespace cellforge::spu {

namespace {

constexpr u32 kLsSize = 0x40000;
constexpr u32 kMaxDmaSize = 0x4000;
constexpr u32 kSpuSnr1Offset = 0x5400Cu;
constexpr u32 kSpuSnr2Offset = 0x5C00Cu;

bool signal_notify_target(u32 eal, bool& second)
{
	if (eal < memory::kRawSpuBase)
	{
		return false;
	}
	const u32 offset = eal & (memory::kRawSpuOffset - 1);
	if (offset == kSpuSnr1Offset)
	{
		second = false;
		return true;
	}
	if (offset == kSpuSnr2Offset)
	{
		second = true;
		return true;
	}
	return false;
}

// Classifies an MFC command byte. Barrier/fence/start bits do not change
// behaviour in the synchronous reference model (ordering is trivially obeyed).
enum class MfcKind
{
	Put,
	Get,
	PutList,
	GetList,
	SndSig,
	AtomicGetLlar,
	AtomicPutLlc,
	AtomicPutLluc,
	AtomicPutQlluc,
	Barrier,
	Sdcr,
	Sdcrz,
	Invalid,
};

MfcKind classify(u8 cmd)
{
	switch (cmd & ~(mfccmd::BARRIER_MASK | mfccmd::FENCE_MASK | mfccmd::START_MASK))
	{
	case mfccmd::SNDSIG:
		return MfcKind::SndSig;
	case mfccmd::PUT:
	case mfccmd::PUTR:
		return MfcKind::Put;
	case mfccmd::GET:
		return MfcKind::Get;
	case mfccmd::PUTL:
	case mfccmd::PUTRL:
		return MfcKind::PutList;
	case mfccmd::GETL:
		return MfcKind::GetList;
	case mfccmd::BARRIER_CMD:
	case mfccmd::EIEIO_CMD:
	case mfccmd::SYNC_CMD:
		return MfcKind::Barrier;
	default:
		break;
	}

	switch (cmd)
	{
	case mfccmd::GETLLAR:
		return MfcKind::AtomicGetLlar;
	case mfccmd::PUTLLC:
		return MfcKind::AtomicPutLlc;
	case mfccmd::PUTLLUC:
		return MfcKind::AtomicPutLluc;
	case mfccmd::PUTQLLUC:
		return MfcKind::AtomicPutQlluc;
	case mfccmd::SDCRT:
	case mfccmd::SDCRTST:
		return MfcKind::Sdcr;
	case mfccmd::SDCRZ:
		return MfcKind::Sdcrz;
	default:
		break;
	}

	return MfcKind::Invalid;
}

// Raises an event (family of latched bits read via SPU_RdEventStat, cleared
// via SPU_WrEventAck). Thin wrapper over `SpuState::set_event`, so the pending
// flag that `rchcnt` reports is updated in exactly one place.
void set_event(SpuState& s, u32 bit)
{
	s.set_event(bit);
}

void publish_tag_stat(SpuState& s, u32 value)
{
	s.mfc_tag_stat = value;
	s.mfc_tag_stat_valid = true;
	s.mfc_tag_update = mfctag::UPDATE_IMMEDIATE;
	s.clear_channel_wait(SpuChannelWaitKind::TagStat);
}

u32 visible_mfc_completed(const SpuState& s)
{
	u32 fenced = 0;
	for (u32 i = 0; i < s.mfc_size; ++i)
	{
		if (!s.mfc_queue[i].active)
		{
			continue;
		}
		if (s.mfc_queue[i].barrier)
		{
			return 0;
		}
		fenced |= 1u << (s.mfc_queue[i].cmd.tag & 0x1f);
	}
	for (u32 i = 0; i < s.mfc_pending_count; ++i)
	{
		const MfcPendingCommand& pending = s.mfc_pending[(s.mfc_pending_head + i) % s.mfc_pending.size()];
		fenced |= 1u << (pending.cmd.tag & 0x1f);
	}
	return s.mfc_tag_completed & ~fenced;
}

MfcListStall* first_active_mfc_barrier(SpuState& s)
{
	for (u32 i = 0; i < s.mfc_size; ++i)
	{
		if (s.mfc_queue[i].active && s.mfc_queue[i].barrier)
		{
			return &s.mfc_queue[i];
		}
	}
	return nullptr;
}

bool mfc_barrier_resident(const SpuState& s)
{
	for (u32 i = 0; i < s.mfc_size; ++i)
	{
		if (s.mfc_queue[i].active && s.mfc_queue[i].barrier)
		{
			return true;
		}
	}
	return false;
}

bool mfc_barrier_at_head(const SpuState& s, const MfcListStall& barrier)
{
	for (u32 i = 0; i < s.mfc_size; ++i)
	{
		if (!s.mfc_queue[i].active)
		{
			continue;
		}
		return &s.mfc_queue[i] == &barrier;
	}
	return false;
}

void publish_list_stall(SpuState& s, const MfcCommand& cmd, u32 ea)
{
	const bool first_unread_stall = !s.mfc_stall_stat_valid;
	s.mfc_stall_stat |= 1u << (cmd.tag & 0x1f);
	s.mfc_stall_stat_valid = true;
	s.mfc_stall_ea = ea;
	s.clear_channel_wait(SpuChannelWaitKind::ListStall);
	if (first_unread_stall)
	{
		set_event(s, spevent::DMA_CMD_STALL_NOTIFY);
	}
}

void sync_mfc_stall_state(SpuState& s)
{
	s.mfc_stall_mask = 0;
	bool first = true;
	for (u32 i = 0; i < s.mfc_size; ++i)
	{
		const MfcListStall& slot = s.mfc_queue[i];
		if (!slot.active || slot.barrier)
		{
			continue;
		}
		s.mfc_stall_mask |= 1u << (slot.cmd.tag & 0x1f);
		if (first)
		{
			s.mfc_stall_ea = slot.ea;
			s.mfc_stall_lsa = slot.lsa;
			s.mfc_stall_bytes_left = slot.bytes_left;
			s.mfc_stall_cmd = slot.cmd;
			first = false;
		}
	}
	s.mfc_list_stalled = s.mfc_stall_mask != 0;
}

bool enqueue_stalled_list(SpuState& s, const MfcCommand& cmd, u32 ea, u32 lsa, u32 bytes_left)
{
	if (s.mfc_size >= s.mfc_queue.size())
	{
		return false;
	}
	MfcListStall& slot = s.mfc_queue[s.mfc_size++];
	slot = {};
	slot.active = true;
	slot.cmd = cmd;
	slot.ea = ea;
	slot.lsa = lsa;
	slot.bytes_left = bytes_left;
	sync_mfc_stall_state(s);
	return true;
}

bool enqueue_mfc_barrier(SpuState& s, const MfcCommand& cmd)
{
	if (s.mfc_size >= s.mfc_queue.size())
	{
		return false;
	}
	MfcListStall& slot = s.mfc_queue[s.mfc_size++];
	slot = {};
	slot.active = true;
	slot.barrier = true;
	slot.cmd = cmd;
	slot.pending_before = s.mfc_pending_count;
	return true;
}

void compact_mfc_queue(SpuState& s)
{
	u32 dst = 0;
	for (u32 src = 0; src < s.mfc_size; ++src)
	{
		if (!s.mfc_queue[src].active)
		{
			continue;
		}
		if (dst != src)
		{
			s.mfc_queue[dst] = s.mfc_queue[src];
		}
		++dst;
	}
	for (u32 i = dst; i < s.mfc_size; ++i)
	{
		s.mfc_queue[i] = {};
	}
	s.mfc_size = dst;
	sync_mfc_stall_state(s);
	if (s.mfc_size + s.mfc_pending_count < s.mfc_queue.size())
	{
		s.clear_channel_wait(SpuChannelWaitKind::MfcCmd);
	}
}

void publish_atomic_stat(SpuState& s, u32 value)
{
	s.mfc_atomic_stat = value;
	s.mfc_atomic_stat_valid = true;
	s.clear_channel_wait(SpuChannelWaitKind::AtomicStat);
}

// The derived events: a lost lock-line reservation and a decrementer underflow.
// Neither is only latched on the command that causes it -- the reference derives
// both from live state on every event collection (`get_events`,
// SPUThread.cpp:5261-5280): `SPU_EVENT_LR` from the reservation snapshot, and
// `SPU_EVENT_TM` from the high word of `read_dec()`. The collection is gated on the
// `mask_hint` the caller passes -- the event mask for a read, the union of the
// written value and the mask for a mask write or an acknowledge (`:5553`, `:6381`,
// `:6409`) -- so an external write to a reserved line, or a decrementer that ran
// past zero, becomes visible at the next event access.
void collect_events(SpuState& s, u32 mask_hint)
{
	if (s.event_mask & ~spevent::IMPLEMENTED)
	{
		s.illegal = true;
		s.illegal_pc = s.pc;
		s.halted = true;
		s.halted_by_halt = true;
		return;
	}
	if ((mask_hint & spevent::LLR_LOST) && s.memory && s.memory->reservation_valid() &&
	    !s.memory->reservation_matches())
	{
		set_event(s, spevent::LLR_LOST);
		// Collecting it drops the reservation (`raddr = 0`, SPUThread.cpp:5267).
		s.memory->reservation_clear();
	}

	if (mask_hint & spevent::DECREMENTER)
	{
		const u64 hi = s.read_dec() >> 32;
		if (hi != 0)
		{
			// Move the start back by the elapsed overflows so the countdown is
			// continuous rather than immediately re-firing (`:5277`).
			s.dec_start_time -= hi << 32;
			set_event(s, spevent::DECREMENTER);
		}
	}
}

void fault(SpuState& s, bool memory_fault = true)
{
	s.illegal = true;
	s.memory_fault = memory_fault;
	s.illegal_pc = s.pc;
	s.halted = true;
	s.halted_by_halt = true;
}

} // namespace

bool spu_event_stat_pending(SpuState& s)
{
	collect_events(s, s.event_mask);
	return s.event_count;
}

bool spu_read_list_element(SpuState& s, u32 ea, DmaListElement& out)
{
	const memory::MemorySpace* mem = s.memory;
	if (!mem || !mem->valid(ea, 8))
	{
		return false;
	}

	const u8* p = mem->cptr(ea);
	out.stall_notify = p[0] & 0x80;
	out.transfer_size = (static_cast<u32>(p[2]) << 8 | p[3]) & 0x7fff;
	out.ea = (static_cast<u32>(p[4]) << 24) | (static_cast<u32>(p[5]) << 16) | (static_cast<u32>(p[6]) << 8) | p[7];
	return true;
}

static void record_dma_transfer(SpuState& s, bool is_get, u32 lsa, u32 eal, u32 size)
{
	++s.dma_counters.transfers;
	if (is_get)
	{
		s.dma_counters.get_bytes += size;
	}
	else
	{
		s.dma_counters.put_bytes += size;
	}
	if (s.trace != nullptr)
	{
		s.trace->record(debug::Stream::Dma, is_get ? 1 : 0, eal, lsa, size,
		                is_get ? "get" : "put");
	}
}

bool spu_dma_transfer(SpuState& s, bool is_get, u32 lsa, u32 eal, u32 size, bool spu_origin)
{
	memory::MemorySpace* mem = s.memory;
	if (!mem)
	{
		++s.dma_counters.faults;
		fault(s);
		return false;
	}

	const u32 ls_base = lsa & 0x3ffff;
	const u32 ls_end = ls_base + size;
	if (ls_end > kLsSize)
	{
		++s.dma_counters.faults;
		fault(s);
		return false;
	}
	u8* ls = s.ls.data.data() + ls_base;

	if (size == 0)
	{
		record_dma_transfer(s, is_get, lsa, eal, size);
		return true;
	}

	if (spu_origin && eal >= memory::kRawSpuBase)
	{
		const u32 rel = eal - memory::kRawSpuBase;
		const u32 slot_offset = rel % memory::kRawSpuOffset;
		if (slot_offset + size - 1 < memory::kSpuLsSize)
		{
			if (is_get)
			{
				const u8* const target = mem->window_cptr(eal, size);
				if (target == nullptr)
				{
					++s.dma_counters.faults;
					fault(s);
					return false;
				}
				std::memcpy(ls, target, size);
			}
			else
			{
				u8* const target = mem->window_ptr(eal, size);
				if (target == nullptr)
				{
					++s.dma_counters.faults;
					fault(s);
					return false;
				}
				std::memcpy(target, ls, size);
			}
			record_dma_transfer(s, is_get, lsa, eal, size);
			return true;
		}
		if (size == 4)
		{
			u32 value = 0;
			if (is_get)
			{
				if (mem->read_u32(eal, value) != memory::AccessResult::ok)
				{
					++s.dma_counters.faults;
					fault(s);
					return false;
				}
				s.ls.write_word(ls_base, value);
			}
			else
			{
				value = s.ls.read_word(ls_base);
				if (mem->write_u32(eal, value) != memory::AccessResult::ok)
				{
					++s.dma_counters.faults;
					fault(s);
					return false;
				}
			}
			record_dma_transfer(s, is_get, lsa, eal, size);
			return true;
		}
		++s.dma_counters.faults;
		fault(s);
		return false;
	}

	if (!mem->valid(eal, size))
	{
		++s.dma_counters.faults;
		fault(s);
		return false;
	}

	u8* ram = mem->ptr(eal);
	if (is_get)
	{
		std::memcpy(ls, ram, size);
	}
	else
	{
		std::memcpy(ram, ls, size);
	}
	record_dma_transfer(s, is_get, lsa, eal, size);
	return true;
}

bool spu_dma_zero(SpuState& s, u32 eal, u32 size, bool spu_origin)
{
	memory::MemorySpace* mem = s.memory;
	if (!mem)
	{
		++s.dma_counters.faults;
		fault(s);
		return false;
	}

	if (size == 0)
	{
		++s.dma_counters.transfers;
		s.dma_counters.zero_bytes += size;
		return true;
	}

	if (spu_origin && eal >= memory::kRawSpuBase)
	{
		const u32 rel = eal - memory::kRawSpuBase;
		const u32 slot_offset = rel % memory::kRawSpuOffset;
		if (slot_offset + size - 1 < memory::kSpuLsSize)
		{
			u8* const target = mem->window_ptr(eal, size);
			if (target == nullptr)
			{
				++s.dma_counters.faults;
				fault(s);
				return false;
			}
			std::memset(target, 0, size);
			++s.dma_counters.transfers;
			s.dma_counters.zero_bytes += size;
			return true;
		}
		if (size == 4 && mem->write_u32(eal, 0) == memory::AccessResult::ok)
		{
			++s.dma_counters.transfers;
			s.dma_counters.zero_bytes += size;
			return true;
		}
		++s.dma_counters.faults;
		fault(s);
		return false;
	}

	// No LSA check: the local store is not a participant in SDCRZ. Only the
	// destination has to be addressable, which is what separates a zero-fill from a
	// PUT here.
	if (!mem->valid(eal, size))
	{
		++s.dma_counters.faults;
		fault(s);
		return false;
	}

	std::memset(mem->ptr(eal), 0, size);
	++s.dma_counters.transfers;
	s.dma_counters.zero_bytes += size;
	return true;
}

bool spu_process_list(SpuState& s, const MfcCommand& cmd, bool is_get, u32 list_ea, u32 cur_lsa, u32 bytes_left)
{
	u32 ea = list_ea & ~7u;
	u32 lsa_cursor = cur_lsa;

	while (bytes_left >= 8)
	{
		DmaListElement el;
		if (!spu_read_list_element(s, ea, el))
		{
			fault(s);
			return false;
		}

		if (el.transfer_size != 0)
		{
			const u32 dst_lsa = lsa_cursor | (el.ea & 0xf);
			if (!spu_dma_transfer(s, is_get, dst_lsa, el.ea, el.transfer_size))
			{
				return false;
			}
			lsa_cursor += (el.transfer_size + 15) & ~15u;
			lsa_cursor &= 0x3fff0;
		}

		bytes_left -= 8;

		if (bytes_left == 0)
		{
			// List exhausted: the final element cannot hold a pending stall.
			break;
		}

		ea += 8;

		if (el.stall_notify)
		{
			// Stall-and-notify: the current element's transfer has been issued;
			// processing pauses before the next element. The resume point is the
			// following element (mirrors RPCS3's item_ptr advance).
			if (!enqueue_stalled_list(s, cmd, ea, lsa_cursor, bytes_left))
			{
				return true;
			}
			publish_list_stall(s, cmd, ea);
			s.mfc_stall_lsa = lsa_cursor;
			s.mfc_stall_bytes_left = bytes_left;
			s.mfc_stall_cmd = cmd;
			return true;
		}
	}
	return false;
}

// Marks a finished command: clears the pending parameter state and folds the
// command's tag into the tag-update logic (RPCS3 checks tag updates whenever a
// command completes).
void complete_command(SpuState& s, const MfcCommand& cmd, bool clear_mfc_param)
{
	if (clear_mfc_param)
	{
		s.mfc_param_valid = false;
	}

	if (cmd.tag < 32)
	{
		s.mfc_tag_completed |= (1u << cmd.tag);
	}

	const u32 completed = visible_mfc_completed(s);
	if (s.mfc_tag_update == mfctag::UPDATE_ANY && completed != 0)
	{
		publish_tag_stat(s, completed);
	}
	else if (s.mfc_tag_update == mfctag::UPDATE_ALL && completed == s.mfc_tag_mask)
	{
		publish_tag_stat(s, completed);
	}
}

void spu_execute_mfc(SpuState& s, const MfcCommand& cmd, bool clear_mfc_param)
{
	if (s.trace != nullptr)
	{
		s.trace->record(debug::Stream::Dma, cmd.cmd, cmd.eal, cmd.lsa, cmd.size, "issue");
	}
	switch (classify(cmd.cmd))
	{
	case MfcKind::Put:
	case MfcKind::Get:
	{
		if (cmd.size > kMaxDmaSize)
		{
			fault(s, false);
			return;
		}
		const bool is_get = classify(cmd.cmd) == MfcKind::Get;
		if (cmd.size != 0 && !spu_dma_transfer(s, is_get, cmd.lsa, cmd.eal, cmd.size))
		{
			return;
		}
		break;
	}
	case MfcKind::PutList:
	case MfcKind::GetList:
	{
		if (cmd.size > kMaxDmaSize)
		{
			fault(s, false);
			return;
		}
		const bool is_get = classify(cmd.cmd) == MfcKind::GetList;
		const u32 lsa_base = cmd.lsa & 0x3fff0;
		const bool stalled = spu_process_list(s, cmd, is_get, cmd.eal, lsa_base, cmd.size);
		if (stalled)
		{
			return;
		}
		break;
	}
	case MfcKind::SndSig:
	{
		if (cmd.size != 4)
		{
			fault(s, false);
			return;
		}
		bool second = false;
		if (signal_notify_target(cmd.eal, second))
		{
			s.set_signal_notify(second, s.ls.read_word(cmd.lsa));
		}
		else if (cmd.size != 0 && !spu_dma_transfer(s, false, cmd.lsa, cmd.eal, cmd.size))
		{
			return;
		}
		break;
	}
	case MfcKind::AtomicGetLlar:
	{
		if (!s.memory || !s.memory->valid(cmd.eal, 16))
		{
			fault(s);
			return;
		}
		if (!spu_dma_transfer(s, true, cmd.lsa, cmd.eal, 16))
		{
			return;
		}
		s.memory->reserve(cmd.eal);
		publish_atomic_stat(s, mfcatomic::GETLLAR_SUCCESS);
		break;
	}
	case MfcKind::AtomicPutLlc:
	{
		const bool ok = s.memory && s.memory->reservation_valid() &&
			s.memory->reservation_ea() == (cmd.eal & ~0x7full) &&
			s.memory->reservation_matches();
		if (ok)
		{
			if (!spu_dma_transfer(s, false, cmd.lsa, cmd.eal, 16))
			{
				return;
			}
			s.memory->reservation_clear();
			publish_atomic_stat(s, mfcatomic::PUTLLC_SUCCESS);
		}
		else
		{
			if (s.memory)
			{
				s.memory->reservation_clear();
			}
			publish_atomic_stat(s, mfcatomic::PUTLLC_FAILURE);
			set_event(s, spevent::LLR_LOST);
		}
		break;
	}
	case MfcKind::AtomicPutLluc:
	{
		if (!spu_dma_transfer(s, false, cmd.lsa, cmd.eal, 16))
		{
			return;
		}
		s.memory->reservation_clear();
		publish_atomic_stat(s, mfcatomic::PUTLLUC_SUCCESS);
		break;
	}
	case MfcKind::AtomicPutQlluc:
	{
		if (!spu_dma_transfer(s, false, cmd.lsa, cmd.eal, 16))
		{
			return;
		}
		s.memory->reservation_clear();
		break;
	}
	case MfcKind::Barrier:
	{
		// Synchronous execution trivially satisfies ordering.
		break;
	}
	case MfcKind::Sdcr:
	{
		break;
	}
	case MfcKind::Sdcrz:
	{
		if (cmd.size > kMaxDmaSize)
		{
			fault(s, false);
			return;
		}
		if (cmd.size != 0 && !spu_dma_zero(s, cmd.eal, cmd.size))
		{
			return;
		}
		break;
	}
	case MfcKind::Invalid:
	default:
	{
		fault(s, false);
		return;
	}
	}

	complete_command(s, cmd, clear_mfc_param);
}

void spu_submit_mfc(SpuState& s, const MfcCommand& cmd)
{
	const MfcKind kind = classify(cmd.cmd);
	const bool blocked = mfc_barrier_resident(s);
	if (kind == MfcKind::Barrier)
	{
		if (s.mfc_size + s.mfc_pending_count == 0)
		{
			spu_execute_mfc(s, cmd);
			return;
		}
		if (s.mfc_size + s.mfc_pending_count >= s.mfc_queue.size() || !enqueue_mfc_barrier(s, cmd))
		{
			fault(s, false);
		}
		return;
	}
	if (!blocked)
	{
		if (!s.mfc_async_enabled)
		{
			spu_execute_mfc(s, cmd);
			return;
		}
		if (kind != MfcKind::Put && kind != MfcKind::Get)
		{
			spu_execute_mfc(s, cmd);
			return;
		}
	}
	if (s.mfc_pending_count >= s.mfc_pending.size())
	{
		fault(s, false);
		return;
	}
	const u32 slot = (s.mfc_pending_head + s.mfc_pending_count) % s.mfc_pending.size();
	s.mfc_pending[slot] = MfcPendingCommand{cmd, s.pc};
	++s.mfc_pending_count;
}

u32 spu_progress_mfc(SpuState& s, u32 max_completions)
{
	auto execute_pending = [&]()
	{
		const MfcPendingCommand pending = s.mfc_pending[s.mfc_pending_head];
		s.mfc_pending[s.mfc_pending_head] = {};
		s.mfc_pending_head = (s.mfc_pending_head + 1) % s.mfc_pending.size();
		--s.mfc_pending_count;
		const u32 resume_pc = s.pc;
		s.pc = pending.issue_pc;
		spu_execute_mfc(s, pending.cmd, false);
		s.pc = resume_pc;
	};

	u32 completed = 0;
	while (completed < max_completions)
	{
		MfcListStall* barrier = first_active_mfc_barrier(s);
		if (barrier != nullptr && barrier->pending_before != 0)
		{
			if (s.mfc_pending_count == 0)
			{
				break;
			}
			execute_pending();
			--barrier->pending_before;
			++completed;
			continue;
		}
		if (barrier != nullptr)
		{
			if (!mfc_barrier_at_head(s, *barrier))
			{
				break;
			}
			const MfcCommand barrier_cmd = barrier->cmd;
			*barrier = {};
			compact_mfc_queue(s);
			complete_command(s, barrier_cmd, false);
			++completed;
			continue;
		}
		if (s.mfc_pending_count == 0)
		{
			break;
		}
		execute_pending();
		++completed;
	}
	if (s.mfc_size + s.mfc_pending_count < s.mfc_queue.size())
	{
		s.clear_channel_wait(SpuChannelWaitKind::MfcCmd);
	}
	return completed;
}

u32 spu_pending_mfc_count(const SpuState& s)
{
	return s.mfc_pending_count;
}

u32 spu_read_channel(SpuState& s, u32 ch)
{
	switch (ch)
	{
	case spuch::EVENT_STAT:
	{
		// Collect a lost reservation before masking, so a line an external writer
		// moved since the GETLLAR shows up in this read (`get_events(mask1)`).
		collect_events(s, s.event_mask);
		// Reading the event status clears the *pending* flag while leaving the
		// latched bits in place (`get_events(..., reading=true)`, SPUThread.cpp:5294).
		// A following `rchcnt` therefore reports zero until a new masked event
		// arrives, even though this read may have returned a bit.
		const u32 v = s.event_status & s.event_mask & spevent::IMPLEMENTED;
		s.event_count = false;
		s.trace_spu("event-read", v, s.event_status, 0u);
		return v;
	}
	case spuch::EVENT_MASK_R:
		return s.event_mask;
	case spuch::SIG_NOTIFY_1:
	{
		const u32 v = s.sig_notify_1_ready ? s.sig_notify_1 : 0;
		s.sig_notify_1_ready = false;
		return v;
	}
	case spuch::SIG_NOTIFY_2:
	{
		const u32 v = s.sig_notify_2_ready ? s.sig_notify_2 : 0;
		s.sig_notify_2_ready = false;
		return v;
	}
	case spuch::DEC_R:
		return static_cast<u32>(s.read_dec());
	case spuch::MACH_STAT:
		return (s.interrupt_enabled ? 1u : 0u) | ((s.status & kSpuStatusIsIsolated) ? 2u : 0u);
	case spuch::SRR0_R:
		return s.srr0;
	case spuch::MFC_RD_TAG_MASK:
		spu_progress_mfc(s);
		return s.mfc_tag_mask;
	case spuch::MFC_RD_TAG_STAT:
	{
		spu_progress_mfc(s);
		const u32 v = s.mfc_tag_stat_valid ? s.mfc_tag_stat : 0;
		s.mfc_tag_stat_valid = false;
		return v;
	}
	case spuch::MFC_RD_LIST_STALL:
	{
		spu_progress_mfc(s);
		const u32 v = s.mfc_stall_stat_valid ? s.mfc_stall_stat : 0;
		s.mfc_stall_stat_valid = false;
		s.mfc_stall_stat = 0;
		return v;
	}
	case spuch::MFC_RD_ATOMIC_STAT:
	{
		spu_progress_mfc(s);
		const u32 v = s.mfc_atomic_stat_valid ? s.mfc_atomic_stat : mfcatomic::PUTLLC_SUCCESS;
		s.mfc_atomic_stat_valid = false;
		return v;
	}
	case spuch::IN_MAILBOX:
	{
		if (s.in_mbox_count == 0)
		{
			if (s.trace != nullptr)
			{
				s.trace->record(debug::Stream::Mailbox, 5, 0, s.trace_slot, 0, "empty");
			}
			return 0;
		}
		const u32 v = s.in_mbox[0];
		const u32 old_count = s.in_mbox_count;
		for (u32 i = 1; i < s.in_mbox_count; i++)
		{
			s.in_mbox[i - 1] = s.in_mbox[i];
		}
		s.in_mbox_count--;
		if (old_count == 4)
		{
			s.set_class_int_stat(1, int2::kInMailboxThreshold);
		}
		if (s.trace != nullptr)
		{
			s.trace->record(debug::Stream::Mailbox, 5, v, s.trace_slot, 1, "pop");
		}
		return v;
	}
	default:
		return 0;
	}
}

void spu_write_channel(SpuState& s, u32 ch, u32 value)
{
	switch (ch)
	{
	case spuch::EVENT_MASK_W:
		// Collect against the union of the new value and the current mask, before
		// the mask changes (`SPU_WrEventMask`, SPUThread.cpp:6381).
		collect_events(s, value | s.event_mask);
		s.event_mask = value;
		s.refresh_event_count();
		s.trace_spu("event-mask", value, s.event_status, s.event_count ? 1u : 0u);
		break;
	case spuch::EVENT_ACK:
	{
		// "Collect" before final acknowledgment (`SPU_WrEventAck`, SPUThread.cpp:6409).
		collect_events(s, value | s.event_mask);
		// Acknowledging `SPU_EVENT_TM` while it is unmasked freezes the decrementer
		// at its current count (`:6417`, `:6428-6432`); `SPU_WrDec` unfreezes it.
		const bool freeze_dec = ((value & spevent::DECREMENTER) & ~s.event_mask) != 0;
		s.event_status &= ~value;
		s.refresh_event_count();
		if (freeze_dec && !s.dec_frozen)
		{
			s.dec_value = static_cast<u32>(s.read_dec());
			s.dec_frozen = true;
		}
		s.trace_spu("event-ack", value, s.event_status, s.dec_frozen ? 1u : 0u);
		break;
	}
	case spuch::DEC_W:
		// Collect a possibly already-occurred underflow before the write resets the
		// countdown (`SPU_WrDec`, SPUThread.cpp:6372-6375).
		collect_events(s, spevent::DECREMENTER);
		s.dec_start_time = s.dec_now;
		s.dec_value = value;
		s.dec_frozen = false;
		break;
	case spuch::SRR0_W:
		s.srr0 = value & 0x3fffc;
		break;
	case spuch::MFC_LSA:
		s.mfc_param.lsa = value;
		s.mfc_param_valid = true;
		break;
	case spuch::MFC_EAH:
		s.mfc_param.eah = value;
		s.mfc_param_valid = true;
		break;
	case spuch::MFC_EAL:
		if (value >= 0xe0000000u)
		{
			std::fprintf(stderr, "[spu-eal] pc=0x%08x value=0x%08x\n", s.pc, value);
		}
		s.mfc_param.eal = value;
		s.mfc_param_valid = true;
		break;
	case spuch::MFC_SIZE:
		s.mfc_param.size = static_cast<u16>(value < 0x10000 ? value : 0xffff);
		s.mfc_param_valid = true;
		break;
	case spuch::MFC_TAGID:
		s.mfc_param.tag = value & 0x1f;
		s.mfc_param_valid = true;
		break;
	case spuch::MFC_CMD:
	{
		if (s.mfc_size + s.mfc_pending_count >= s.mfc_queue.size())
		{
			s.set_channel_wait(SpuChannelWaitKind::MfcCmd);
			return;
		}
		s.clear_channel_wait(SpuChannelWaitKind::MfcCmd);
		MfcCommand cmd = s.mfc_param;
		cmd.cmd = static_cast<u8>(value & 0xff);
		s.mfc_param_valid = false;
		spu_submit_mfc(s, cmd);
		break;
	}
	case spuch::MFC_WR_TAG_MASK:
		s.mfc_tag_mask = value;
		{
			const u32 completed = visible_mfc_completed(s);
			if (s.mfc_tag_update == mfctag::UPDATE_ANY && completed != 0)
			{
				publish_tag_stat(s, completed);
			}
			else if (s.mfc_tag_update == mfctag::UPDATE_ALL && completed == value)
			{
				publish_tag_stat(s, completed);
			}
		}
		break;
	case spuch::MFC_WR_TAG_UPDATE:
	{
		if (value > mfctag::UPDATE_ALL)
		{
			break;
		}
		const u32 completed = visible_mfc_completed(s);
		if (value == mfctag::UPDATE_IMMEDIATE)
		{
			publish_tag_stat(s, completed);
		}
		else if (value == mfctag::UPDATE_ANY && completed != 0)
		{
			publish_tag_stat(s, completed);
		}
		else if (value == mfctag::UPDATE_ALL && completed == s.mfc_tag_mask)
		{
			publish_tag_stat(s, completed);
		}
		else
		{
			s.mfc_tag_update = value;
		}
		break;
	}
	case spuch::MFC_WR_LIST_STALL_ACK:
	{
		if (s.mfc_stall_mask == 0 && s.mfc_list_stalled && s.mfc_size == 0)
		{
			(void)enqueue_stalled_list(s, s.mfc_stall_cmd, s.mfc_stall_ea, s.mfc_stall_lsa, s.mfc_stall_bytes_left);
		}
		const u32 tag = value & 0x1f;
		const u32 tag_mask = 1u << tag;
		if ((s.mfc_stall_mask & tag_mask) == 0)
		{
			break;
		}
		s.mfc_stall_mask &= ~tag_mask;
		for (u32 i = 0; i < s.mfc_size; ++i)
		{
			if (s.mfc_queue[i].active && !s.mfc_queue[i].barrier && !s.mfc_queue[i].resumed && s.mfc_queue[i].cmd.tag == tag)
			{
				s.mfc_queue[i].resumed = true;
			}
		}
		for (u32 i = 0; i < s.mfc_size; ++i)
		{
			if (!s.mfc_queue[i].active || s.mfc_queue[i].barrier || !s.mfc_queue[i].resumed)
			{
				continue;
			}
			const MfcListStall slot = s.mfc_queue[i];
			s.mfc_queue[i] = {};
			const bool is_get = classify(slot.cmd.cmd) == MfcKind::GetList;
			const bool stalled = spu_process_list(s, slot.cmd, is_get, slot.ea, slot.lsa, slot.bytes_left);
			if (!stalled)
			{
				complete_command(s, slot.cmd, true);
			}
		}
		compact_mfc_queue(s);
		break;
	}
	case spuch::OUT_MAILBOX:
		s.push_out_mailbox(value);
		break;
	case spuch::OUT_INTR_MAILBOX:
		s.push_out_intr_mailbox(value);
		break;
	default:
		// Reserved / read-only channels: writes are ignored.
		break;
	}
}

u32 spu_channel_count(SpuState& s, u32 ch)
{
	switch (ch)
	{
	case spuch::EVENT_STAT:
	{
		// The reference reports the *pending* flag here, not a popcount of the
		// latched bits (`count_ch_value`: `return u32(get_events().count)`,
		// SPUThread.cpp:5367), so two masked events still report a count of one.
		collect_events(s, spevent::IMPLEMENTED);
		return s.event_count ? 1u : 0u;
	}
	case spuch::EVENT_MASK_W:
	case spuch::EVENT_ACK:
	case spuch::SPU_SET_BKMK_TAG:
	case spuch::SPU_PM_START_EV:
	case spuch::SPU_PM_STOP_EV:
	case spuch::DEC_W:
	case spuch::DEC_R:
	case spuch::EVENT_MASK_R:
	case spuch::MACH_STAT:
	case spuch::SRR0_W:
	case spuch::SRR0_R:
	case spuch::MFC_RD_TAG_MASK:
	case spuch::MFC_LSA:
	case spuch::MFC_EAH:
	case spuch::MFC_EAL:
	case spuch::MFC_SIZE:
	case spuch::MFC_TAGID:
	case spuch::MFC_WR_TAG_MASK:
	case spuch::MFC_WR_TAG_UPDATE:
	case spuch::MFC_WR_LIST_STALL_ACK:
		return 1;
	case spuch::SIG_NOTIFY_1:
		return s.sig_notify_1_ready ? 1u : 0u;
	case spuch::SIG_NOTIFY_2:
		return s.sig_notify_2_ready ? 1u : 0u;
	case spuch::MFC_RD_TAG_STAT:
		return s.mfc_tag_stat_valid ? 1u : 0u;
	case spuch::MFC_RD_LIST_STALL:
		return s.mfc_stall_stat_valid ? 1u : 0u;
	case spuch::MFC_RD_ATOMIC_STAT:
		return s.mfc_atomic_stat_valid ? 1u : 0u;
	case spuch::MFC_CMD:
		return 16u - s.mfc_size - s.mfc_pending_count;
	case spuch::OUT_MAILBOX:
		return (s.out_mbox_count == 0) ? 1u : 0u;
	case spuch::OUT_INTR_MAILBOX:
		return (s.out_intr_mbox_count == 0) ? 1u : 0u;
	case spuch::IN_MAILBOX:
		return s.in_mbox_count;
	default:
		return 0;
	}
}

} // namespace cellforge::spu
