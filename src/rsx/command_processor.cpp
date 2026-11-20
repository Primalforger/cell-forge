#include "command_processor.h"
#include "vertex_data_state.h"

#include <cstdio>
#include <cstdlib>

namespace cellforge::rsx {

namespace {

u32 byte_swap_semaphore_value(u32 value)
{
	return (value & 0xff00ff00u) | ((value & 0xffu) << 16) | ((value >> 16) & 0xffu);
}

} // namespace

DrawRangeArgs decode_draw_range(u32 value)
{
	DrawRangeArgs args;
	args.first = value & 0x00ffffffu;
	// The stored count is count-1.
	args.count = ((value >> 24) & 0xffu) + 1u;
	return args;
}

bool CommandProcessor::push_modifier_change(u32 reg, u32 value)
{
	CommandBarrierType type;
	u32 index = 0;

	if (reg == kRegVertexDataBaseOffset)
	{
		type = CommandBarrierType::vertex_base_modifier;
	}
	else if (reg == kRegVertexDataBaseIndex)
	{
		type = CommandBarrierType::index_base_modifier;
	}
	else if (reg >= kRegVertexDataArrayOffset &&
	         reg < kRegVertexDataArrayOffset + kVertexAttributeCount * 4u)
	{
		type = CommandBarrierType::vertex_array_offset_modifier;
		index = (reg - kRegVertexDataArrayOffset) / 4u;
	}
	else
	{
		return false;
	}

	// `push_draw_parameter_change` rolls the register back to the latch and
	// reinserts the value as a barrier on the current range, so the register
	// file keeps its previous value and the new one applies from that range on.
	// Outside a draw it returns before the rollback, so the value applies
	// immediately instead; the false return tells the caller to do that.
	//
	// Note the reference cannot early-out on "value == latch" here, because a
	// previous change may still be sitting in a pending barrier. Two writes in a
	// row must both survive, so this deliberately makes no such check.
	clause_.insert_command_barrier(type, value, 0, index);
	return true;
}

bool CommandProcessor::submit(const RegisterPair& pair)
{
	// Modifier registers are handled before the switch: the switch matches on
	// `reg & 0xfffc`, which cannot distinguish the 16 array offset registers.
	if (push_modifier_change(pair.reg, pair.value))
	{
		return true;
	}

	// Route to a handler first: a draw command has to act on the processor's
	// state at write time, not just land in the register file.
	switch (pair.reg & 0xfffcu)
	{
	case kRegSetBeginEnd:
		set_begin_end(pair.value);
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegArrayElement16:
		set_array_element16(pair.value);
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegArrayElement32:
		set_array_element32(pair.value);
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegDrawArrays:
		draw_arrays(pair.value);
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegDrawIndexArray:
		draw_index_array(pair.value);
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegInlineArray:
		draw_inline_array(pair.value);
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegSemaphoreOffset406e:
		semaphore_offset_406e_ = pair.value;
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegSemaphoreAcquire406e:
		sync_events_.push_back(
		    SyncEvent{SyncEventType::semaphore_acquire, semaphore_offset_406e_, pair.value});
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegSemaphoreRelease406e:
		if ((semaphore_offset_406e_ & 3u) == 0)
		{
			sync_events_.push_back(
			    SyncEvent{SyncEventType::label_write, semaphore_offset_406e_, pair.value});
		}
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegSemaphoreOffset4097:
		semaphore_offset_4097_ = pair.value;
		if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
		{
			std::fprintf(stderr, "gcm_cmd sem_offset4097=0x%x\n", pair.value);
		}
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegBackEndWriteSemaphoreRelease:
		if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
		{
			std::fprintf(stderr, "gcm_cmd sem_release4097 raw=0x%08x swapped=0x%08x off=0x%x\n",
			             pair.value, byte_swap_semaphore_value(pair.value),
			             semaphore_offset_4097_);
		}
		if ((semaphore_offset_4097_ & 15u) == 0)
		{
			sync_events_.push_back(SyncEvent{SyncEventType::label_write,
			                                 semaphore_offset_4097_,
			                                 byte_swap_semaphore_value(pair.value)});
		}
		registers_.set(pair.reg, pair.value);
		return true;

	case kRegTextureReadSemaphoreRelease:
		if ((semaphore_offset_4097_ & 15u) == 0)
		{
			sync_events_.push_back(
			    SyncEvent{SyncEventType::label_write, semaphore_offset_4097_, pair.value});
		}
		registers_.set(pair.reg, pair.value);
		return true;

	default:
		if (pair.reg == kRegSetReference)
		{
			reference_value_ = pair.value;
			reference_seen_ = true;
		}
		// Not a draw command; just record it.
		return registers_.set(pair.reg, pair.value);
	}
}

bool CommandProcessor::take_reference(u32& value)
{
	if (!reference_seen_)
	{
		return false;
	}
	value = reference_value_;
	reference_seen_ = false;
	return true;
}

std::vector<SyncEvent> CommandProcessor::take_sync_events()
{
	std::vector<SyncEvent> out;
	out.swap(sync_events_);
	return out;
}

bool CommandProcessor::next(FifoControl& fifo, RegisterPair& pair)
{
	for (;;)
	{
		fifo.read(pair);
		if (pair.reg == kFifoNop)
		{
			// A zero-length packet is a legal no-op rather than the end of the
			// stream. The reference puller returns from one iteration and its
			// outer loop reads again, so a batch has to skip it too; stopping
			// here would silently strand every packet behind the NOP.
			continue;
		}
		if (is_flow_control(pair.reg))
		{
			// The FIFO hands control words back verbatim. Jumps move GET to
			// their target; the spin argument keeps the puller parked while the
			// target still holds the jump itself, and lets a newer command at
			// that address release it. Calls save the word after the call and
			// returns restore it (RPCS3 allows only one call layer).
			if ((pair.reg & kMethodOldJumpCmdMask) == kMethodOldJumpCmd)
			{
				fifo.set_get(pair.reg & kMethodOldJumpOffsetMask, pair.reg);
				continue;
			}
			if ((pair.reg & kMethodNewJumpCmdMask) == kMethodNewJumpCmd)
			{
				fifo.set_get(pair.reg & kMethodNewJumpOffsetMask, pair.reg);
				continue;
			}
			if ((pair.reg & kMethodCallCmdMask) == kMethodCallCmd)
			{
				if (call_active_)
				{
					return false;
				}
				call_return_ = fifo.get();
				call_active_ = true;
				fifo.set_get(pair.reg & kMethodCallOffsetMask);
				continue;
			}
			if ((pair.reg & kMethodReturnMask) == kMethodReturnCmd)
			{
				if (!call_active_)
				{
					return false;
				}
				fifo.set_get(call_return_);
				call_active_ = false;
				continue;
			}
		}
		const bool valid = !(pair.reg & ~0xfffcu);
		if (!valid && std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
		{
			std::fprintf(stderr, "gcm_cmd stop reg=0x%08x value=0x%08x at=0x%x\n",
			             pair.reg, pair.value, fifo.get());
		}
		return valid;
	}
}

u32 CommandProcessor::run(FifoControl& fifo)
{
	const u32 before = static_cast<u32>(draws_.size());
	RegisterPair pair;
	while (next(fifo, pair))
	{
		submit(pair);
	}
	return static_cast<u32>(draws_.size()) - before;
}

std::vector<DrawCall> CommandProcessor::take_draws()
{
	std::vector<DrawCall> out;
	out.swap(draws_);
	return out;
}

void CommandProcessor::set_begin_end(u32 value)
{
	// Only the low byte carries the primitive; the upper bits are ignored.
	if (const u8 prim = static_cast<u8>(value))
	{
		const auto primitive = to_primitive_type(prim);
		if (!primitive)
		{
			// RPCS3 keeps the clause open and warns. We count it so a test
			// can assert the malformed case was seen.
			in_begin_end_ = true;
			invalid_primitive_count_++;
			return;
		}

		clause_.reset(*primitive);
		in_begin_end_ = true;
		return;
	}

	// A zero argument closes the current clause.
	end_clause();
}

void CommandProcessor::end_clause()
{
	if (!clause_.empty())
	{
		clause_.set_immediate_draw(false);
		clause_.compile();
		draws_.push_back(clause_.to_draw_call());
	}

	if (!in_begin_end_)
	{
		// An END with no matching BEGIN (or an already-closed clause) leaves
		// the processor idle.
		return;
	}
	in_begin_end_ = false;
}

void CommandProcessor::set_array_element16(u32 value)
{
	// Array elements are only meaningful inside a BEGIN/END bracket; outside
	// one they are stale writes and are dropped.
	if (!in_begin_end_)
	{
		return;
	}
	clause_.append_inline_vertex(value & 0xffffu);
	clause_.append_inline_vertex(value >> 16);
}

void CommandProcessor::set_array_element32(u32 value)
{
	if (!in_begin_end_)
	{
		return;
	}
	clause_.append_inline_vertex(value);
}

void CommandProcessor::draw_arrays(u32 value)
{
	if (!in_begin_end_)
	{
		return;
	}
	clause_.set_command(DrawCommand::array);
	const DrawRangeArgs args = decode_draw_range(value);
	clause_.append(args.first, args.count);
}

void CommandProcessor::draw_index_array(u32 value)
{
	if (!in_begin_end_)
	{
		return;
	}
	clause_.set_command(DrawCommand::indexed);
	const DrawRangeArgs args = decode_draw_range(value);
	clause_.append(args.first, args.count);
}

void CommandProcessor::draw_inline_array(u32 value)
{
	if (!in_begin_end_)
	{
		return;
	}
	clause_.set_command(DrawCommand::inlined_array);
	clause_.append_inline_vertex(value);
}

} // namespace cellforge::rsx
