#include "fifo.h"

namespace cellforge::rsx {

bool is_flow_control(u32 command)
{
	if ((command & kMethodOldJumpCmdMask) == kMethodOldJumpCmd)
	{
		return true;
	}
	if ((command & kMethodNewJumpCmdMask) == kMethodNewJumpCmd)
	{
		return true;
	}
	if ((command & kMethodCallCmdMask) == kMethodCallCmd)
	{
		return true;
	}
	if ((command & kMethodReturnMask) == kMethodReturnCmd)
	{
		return true;
	}
	return false;
}

CommandInfo decode_command(u32 command)
{
	CommandInfo info;

	// The "non-method" bit pattern covers jump/call/return plus a set of
	// encodings with no defined meaning. Flow control is passed through to the
	// consumer; anything else in this space is malformed.
	if (command & kMethodNonMethodCmdMask)
	{
		info.flow_control = is_flow_control(command);
		info.malformed = !info.flow_control;
		return info;
	}

	info.count = (command >> 18) & 0x7ff;
	info.reg = command & 0xfffc;
	info.increment = (command & kMethodNonIncrementCmdMask) != kMethodNonIncrementCmd;
	return info;
}

FifoControl::FifoControl()
	: dma_(new u8[kDmaWindowSize])
{
	reset();
}

void FifoControl::reset()
{
	put_ = 0;
	get_ = 0;
	command_ = 0;
	command_reg_ = 0;
	command_inc_ = 4;
	packet_start_reg_ = 0;
	packet_count_ = 0;
	packet_index_ = 0;
	packet_increment_ = true;
	remaining_ = 0;
	memwatch_armed_ = false;
	state_ = FifoState::running;
}

bool FifoControl::window_valid(u32 offset, u32 size) const
{
	// 64-bit arithmetic: `offset + size` wraps in u32 at the top of the window.
	return static_cast<u64>(offset) + static_cast<u64>(size) <= kDmaWindowSize;
}

void FifoControl::push(u32 command)
{
	u8* p = window_ptr(put_);
	p[0] = static_cast<u8>(command >> 24);
	p[1] = static_cast<u8>(command >> 16);
	p[2] = static_cast<u8>(command >> 8);
	p[3] = static_cast<u8>(command);
	put_ = (put_ + 4) & kDmaWindowMask;
}

void FifoControl::set_put(u32 put)
{
	put_ = put & kDmaWindowMask;
}

void FifoControl::push_array(const u32* commands, std::size_t count)
{
	for (std::size_t i = 0; i < count; i++)
	{
		push(commands[i]);
	}
}

bool FifoControl::fetch(u32& out) const
{
	if (get_ == put_)
	{
		return false;
	}
	const u8* p = dma_.get() + get_;
	out = (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
	return true;
}

void FifoControl::read(RegisterPair& data)
{
	// The guest's spin sentinel is a one-shot check made *before* any command
	// is consumed. While the puller sits on the armed word and that word still
	// holds the sentinel, the FIFO reports itself empty so the puller stays
	// parked; the moment the guest overwrites the sentinel, reading proceeds.
	// The arm is cleared either way, so it only ever defers one read.
	if (memwatch_armed_)
	{
		if (get_ == memwatch_addr_)
		{
			// Read the window directly rather than through fetch(): the
			// sentinel is a plain guest word, and whether PUT has moved past
			// it is irrelevant to the comparison.
			const u8* p = dma_.get() + get_;
			const u32 word = (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
			if (word == memwatch_cmp_)
			{
				state_ = FifoState::spinning;
				data.reg = kFifoEmpty;
				return;
			}
		}
		memwatch_armed_ = false;
		// The sentinel is no longer being waited on, so the puller is no
		// longer spinning even if the next word turns out to be malformed.
		state_ = FifoState::running;
	}

	// Mid-packet: the remaining arguments are already accounted for, so serve
	// them without re-reading a command word.
	if (remaining_)
	{
		u32 arg = 0;
		if (!fetch(arg))
		{
			data.reg = kFifoEmpty;
			return;
		}
		get_ = (get_ + 4) & kDmaWindowMask;
		data.set(command_reg_, arg);
		data.packet_start_reg = packet_start_reg_;
		data.packet_index = packet_index_++;
		data.packet_count = packet_count_;
		data.packet_increment = packet_increment_;
		command_reg_ = (command_reg_ + command_inc_) & 0xfffc;
		remaining_--;
		return;
	}

	u32 cmd = 0;
	if (!fetch(cmd))
	{
		// PUT == GET. This is also the address a guest spin loop parks on, so
		// the distinction between "idle" and "waiting" lives in `state_`.
		state_ = FifoState::empty;
		data.reg = kFifoEmpty;
		return;
	}

	command_ = cmd;

	const CommandInfo info = decode_command(cmd);
	if (info.malformed)
	{
		data.reg = kFifoError;
		return;
	}
	if (info.flow_control)
	{
		// Consumed but not decoded: hand the word back so the consumer sees
		// the jump/call/return encoding itself.
		get_ = (get_ + 4) & kDmaWindowMask;
		data.reg = cmd;
		return;
	}

	if (info.count == 0)
	{
		// A zero-length packet is a NOP: it still occupies a word.
		get_ = (get_ + 4) & kDmaWindowMask;
		state_ = FifoState::nop;
		data.reg = kFifoNop;
		return;
	}

	// The first argument is delivered with the command itself, so only the
	// *rest* of the packet is owed. Arming the counter for a one-argument
	// packet would leave it borrowed.
	if (info.count > 1)
	{
		command_reg_ = info.reg;
		command_inc_ = info.increment ? 4u : 0u;
		packet_start_reg_ = info.reg;
		packet_count_ = info.count;
		packet_index_ = 0;
		packet_increment_ = info.increment;
		remaining_ = info.count - 1;
	}

	// Step past the command word before looking at the first argument; the
	// argument always follows the command it belongs to.
	get_ = (get_ + 4) & kDmaWindowMask;
	state_ = FifoState::running;

	u32 arg = 0;
	if (!fetch(arg))
	{
		// The command word is consumed but its first argument has not arrived.
		// Owe the whole packet and resume at the register it started on.
		command_reg_ = info.reg;
		command_inc_ = info.increment ? 4u : 0u;
		packet_start_reg_ = info.reg;
		packet_count_ = info.count;
		packet_index_ = 0;
		packet_increment_ = info.increment;
		remaining_ = info.count;
		data.reg = kFifoEmpty;
		return;
	}

	get_ = (get_ + 4) & kDmaWindowMask;
	data.set(info.reg, arg);
	data.packet_start_reg = info.reg;
	data.packet_index = 0;
	data.packet_count = info.count;
	data.packet_increment = info.increment;
	packet_start_reg_ = info.reg;
	packet_count_ = info.count;
	packet_index_ = 1;
	packet_increment_ = info.increment;
	command_reg_ = (info.reg + command_inc_) & 0xfffc;
}

bool FifoControl::skip_methods(u32 count)
{
	if (remaining_ > count)
	{
		command_reg_ = (command_reg_ + command_inc_ * count) & 0xfffc;
		packet_index_ += count;
		remaining_ -= count;
		get_ = (get_ + 4 * count) & kDmaWindowMask;
		return true;
	}

	// The batch runs past what is left: consume the remainder and report that
	// the caller must fall back to reading words one at a time.
	get_ = (get_ + 4 * remaining_) & kDmaWindowMask;
	packet_index_ += remaining_;
	remaining_ = 0;
	return false;
}

void FifoControl::set_get(u32 get, u32 spin_command)
{
	const u32 target = get & kDmaWindowMask;

	// A spin is only meaningful if the puller is already parked on the word
	// the guest wants waited on; otherwise GET would have to move to arm it,
	// which is the non-spinning case. RPCS3 checks m_ctrl->get == get here.
	if (spin_command != 0 && get_ == target)
	{
		memwatch_addr_ = target;
		memwatch_cmp_ = spin_command;
		memwatch_armed_ = true;
		state_ = FifoState::spinning;
		return;
	}

	get_ = target;
	memwatch_armed_ = false;
	remaining_ = 0;
	state_ = FifoState::running;
}

void FifoControl::sync_get()
{
	// Publishing GET is the puller's release; a single-threaded model has
	// nothing to flush, but the hook keeps the recovery path explicit.
	remaining_ = 0;
}

} // namespace cellforge::rsx
