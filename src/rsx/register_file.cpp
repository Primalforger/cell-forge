#include "register_file.h"

namespace cellforge::rsx {

RegisterFile::RegisterFile()
	: values_(kRegisterCount, 0)
{
}

bool RegisterFile::is_ignored(u32 byte_offset)
{
	const u32 offset = byte_offset & ~3u;
	for (const IgnoredRange& range : kIgnoredRanges)
	{
		if (offset >= range.byte_offset && offset < range.byte_offset + range.count * 4)
		{
			return true;
		}
	}
	return false;
}

void RegisterFile::mark_dirty(u32 slot)
{
	if (!has_dirty_)
	{
		dirty_low_ = slot;
		dirty_high_ = slot;
		has_dirty_ = true;
		return;
	}
	if (slot < dirty_low_)
	{
		dirty_low_ = slot;
	}
	if (slot > dirty_high_)
	{
		dirty_high_ = slot;
	}
}

bool RegisterFile::set(u32 byte_offset, u32 value)
{
	// Only the low two bits are alignment. Masking the whole 16-bit field here
	// would make the bounds check vacuous: an offset like 0x10000 would alias
	// onto register 0 instead of being rejected.
	const u32 offset = byte_offset & ~3u;
	if (offset >= kRegisterSpaceBytes)
	{
		return false;
	}
	if (is_ignored(offset))
	{
		// Cache-invalidate style register: the write is a no-op by design, and
		// must not make the file dirty or a state save would carry it.
		return false;
	}
	const u32 slot = offset >> 2;
	values_[slot] = value;
	mark_dirty(slot);
	return true;
}

u32 RegisterFile::get(u32 byte_offset) const
{
	const u32 offset = byte_offset & ~3u;
	if (offset >= kRegisterSpaceBytes)
	{
		return 0;
	}
	return values_[offset >> 2];
}

bool RegisterFile::apply(const RegisterPair& pair)
{
	// Control words share the channel with real register writes; none of them
	// names a register in the 0x0000-0xfffc space.
	if (pair.reg & ~0xfffcu)
	{
		return false;
	}
	return set(pair.reg, pair.value);
}

RegisterSnapshot RegisterFile::snapshot()
{
	RegisterSnapshot snap;
	snap.values = values_;
	snap.dirty_low = dirty_low_;
	snap.dirty_high = dirty_high_;
	snap.has_dirty = has_dirty_;

	// The capture now owns the state; further writes start a new dirty range.
	has_dirty_ = false;
	dirty_low_ = 0;
	dirty_high_ = 0;
	return snap;
}

void RegisterFile::restore(const RegisterSnapshot& snap)
{
	values_ = snap.values;
	has_dirty_ = false;
	dirty_low_ = 0;
	dirty_high_ = 0;
}

void RegisterFile::clear()
{
	values_.assign(kRegisterCount, 0);
	has_dirty_ = false;
	dirty_low_ = 0;
	dirty_high_ = 0;
}

} // namespace cellforge::rsx
