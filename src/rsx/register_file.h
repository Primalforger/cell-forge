#pragma once

#include "fifo.h"

#include <cstddef>
#include <vector>

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// The RSX register file (roadmap #26 "Registers").
//
// The command FIFO delivers (byte_offset, value) pairs; this is where they
// land. The register space is 64 KiB of byte offsets, i.e. 0x4000 32-bit
// slots, indexed by `byte_offset >> 2` -- the same division RPCS3 uses when
// it declares NV4097_INVALIDATE_ZCULL as `0x234 >> 2`.
//
// Two behaviours from RPCS3's `flattening_helper` are reproduced here:
//
//   * Some registers are *always ignored*. A handful of invalidate commands
//     are written by games (PSLight clears VERTEX_FILE[0-2]) purely as cache
//     hints; they have no state a capture needs to reproduce, so storing them
//     would make every state save carry noise. Writes to them are dropped.
//
//   * Register state is snapshotted for capture. Rather than copying 64 KiB on
//     every save, the file tracks the dirty range since the last snapshot, so
//     a save costs what actually changed.
// ---------------------------------------------------------------------------

// The register space is addressed by a 16-bit byte offset.
inline constexpr u32 kRegisterSpaceBytes = 0x10000;
inline constexpr u32 kRegisterCount = kRegisterSpaceBytes / 4; // 0x4000 slots

// Registers RPCS3 marks `always_ignore` (Emu/RSX/RSXFIFO.h, mirroring
// Emu/RSX/NV47/FW/nv4097.cpp). Each entry is a byte offset; `count` is how
// many consecutive registers the range covers.
struct IgnoredRange
{
	u32 byte_offset;
	u32 count;
};

// The ignore list, verbatim from RPCS3's flattening_helper.
inline constexpr IgnoredRange kIgnoredRanges[] = {
	{0x1714, 3}, // NV4097_INVALIDATE_VERTEX_FILE[0-2] (PSLight clears these)
	{0x1710, 1}, // NV4097_INVALIDATE_VERTEX_CACHE_FILE
	{0x1fd8, 1}, // NV4097_INVALIDATE_L2
	{0x0234, 1}, // NV4097_INVALIDATE_ZCULL
};

// A snapshot of the register file: the full slot array plus the dirty range
// it covers, so a restore can put back only what a capture touched.
struct RegisterSnapshot
{
	std::vector<u32> values;
	u32 dirty_low = 0;
	u32 dirty_high = 0;
	bool has_dirty = false;
};

class RegisterFile
{
public:
	RegisterFile();

	// Stores `value` at the register named by the 16-bit byte offset. Returns
	// false when the offset is outside the register space, or when the
	// register is on the ignore list (the write is dropped either way).
	bool set(u32 byte_offset, u32 value);

	// Reads a register. Out-of-space offsets return 0; use `in_range` to tell
	// a genuine zero from an absent register.
	u32 get(u32 byte_offset) const;

	// The register space is addressed by a 16-bit byte offset. Only the low
	// two bits are alignment, so an offset with bits above 15 set names no
	// register and is rejected rather than aliased onto a low one.
	bool in_range(u32 byte_offset) const { return (byte_offset & ~3u) < kRegisterSpaceBytes; }

	// Applies a decoded FIFO entry. Control words (FIFO_NOP, _EMPTY, _ERROR,
	// jump/call/return) are not register writes and are rejected, so the
	// caller can tell them apart from a write that was merely ignored.
	bool apply(const RegisterPair& pair);

	// True when the write named a register on the always-ignore list.
	static bool is_ignored(u32 byte_offset);

	// ---- dirty tracking ---------------------------------------------------

	// True when any register has been written since the last snapshot.
	bool dirty() const { return has_dirty_; }

	// The inclusive slot range written since the last snapshot.
	u32 dirty_low() const { return dirty_low_; }
	u32 dirty_high() const { return dirty_high_; }

	// Captures the current register state and clears the dirty range.
	RegisterSnapshot snapshot();

	// Restores a snapshot wholesale, clearing the dirty range.
	void restore(const RegisterSnapshot& snapshot);

	void clear();

private:
	static u32 slot_of(u32 byte_offset) { return (byte_offset & ~3u) >> 2; }

	void mark_dirty(u32 slot);

	std::vector<u32> values_;
	u32 dirty_low_ = 0;
	u32 dirty_high_ = 0;
	bool has_dirty_ = false;
};

} // namespace cellforge::rsx
