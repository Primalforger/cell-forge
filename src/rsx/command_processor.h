#pragma once

#include "draw_call.h"
#include "fifo.h"
#include "register_file.h"

#include <vector>

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// The command processor: turns register writes into draw calls.
//
// This is the slice above the register file. Games never push a whole draw at
// once; they write SET_BEGIN_END, then a stream of ARRAY_ELEMENT / DRAW_*
// commands, then SET_BEGIN_END again. The processor tracks that bracket and
// emits a DrawCall on the closing write (nv4097.cpp `set_begin_end`).
// ---------------------------------------------------------------------------

// Byte offsets (gcm_enums.h: the `NV4097_*` enums are these values >> 2).
inline constexpr u32 kRegSetBeginEnd = 0x1808;
inline constexpr u32 kRegArrayElement16 = 0x180c;
inline constexpr u32 kRegArrayElement32 = 0x1810;
inline constexpr u32 kRegDrawArrays = 0x1814;
inline constexpr u32 kRegInlineArray = 0x1818;
inline constexpr u32 kRegDrawIndexArray = 0x1824;
inline constexpr u32 kRegSetReference = 0x0050;
inline constexpr u32 kRegSemaphoreOffset406e = 0x0064;
inline constexpr u32 kRegSemaphoreAcquire406e = 0x0068;
inline constexpr u32 kRegSemaphoreRelease406e = 0x006c;
inline constexpr u32 kRegSemaphoreOffset4097 = 0x1d6c;
inline constexpr u32 kRegBackEndWriteSemaphoreRelease = 0x1d70;
inline constexpr u32 kRegTextureReadSemaphoreRelease = 0x1d74;

enum class SyncEventType : u8
{
	label_write,
	semaphore_acquire,
};

// A guest-visible synchronization operation observed in the FIFO. `offset` is
// relative to the RSX label/report area; the kernel maps it to guest memory.
struct SyncEvent
{
	SyncEventType type = SyncEventType::label_write;
	u32 offset = 0;
	u32 value = 0;
};

// `start` is bits [0:24), `count` is bits [24:32) with a +1 bias
// (rsx_decode.h, registers_decoder<NV4097_DRAW_ARRAYS/DRAW_INDEX_ARRAY>).
struct DrawRangeArgs
{
	u32 first;
	u32 count;
};
DrawRangeArgs decode_draw_range(u32 value);

class CommandProcessor
{
public:
	CommandProcessor() = default;

	// Feeds one register write. Returns true if it was a draw-relevant
	// command (i.e. it was actually interpreted, not merely stored).
	bool submit(const RegisterPair& pair);

	// Pulls the FIFO and interprets every entry, returning how many draw
	// calls completed.
	u32 run(FifoControl& fifo);

	// Pulls the next register write, skipping zero-length NOP packets and
	// following jump/call/return control words. Returns false at any other
	// control word (empty, error, spinning, malformed call/return), so a batch
	// stops where the puller would hand control back. Exposed so a layer that
	// owns state of its own can route every pair through its own submit instead
	// of calling `run`, which would bypass it.
	bool next(FifoControl& fifo, RegisterPair& pair);

	// Drains completed draw calls out of the processor.
	std::vector<DrawCall> take_draws();
	bool has_pending_draws() const { return !draws_.empty(); }

	// Consumes the most recent NV406E_SET_REFERENCE value, if one was seen.
	bool take_reference(u32& value);

	// Drains label writes and semaphore waits in command-stream order.
	std::vector<SyncEvent> take_sync_events();

	bool in_begin_end() const { return in_begin_end_; }
	const DrawClause& clause() const { return clause_; }

	// How many times a register write was rejected as a malformed primitive.
	u32 invalid_primitive_count() const { return invalid_primitive_count_; }

	// The deferred vertex data changes recorded for the clause in progress.
	const std::vector<CommandBarrier>& pending_command_barriers() const
	{
		return clause_.command_barriers();
	}

private:
	// Turns a modifier register write into a deferred barrier. Returns false if
	// `reg` is not a modifier register.
	bool push_modifier_change(u32 reg, u32 value);

	void set_begin_end(u32 value);
	void set_array_element16(u32 value);
	void set_array_element32(u32 value);
	void draw_arrays(u32 value);
	void draw_index_array(u32 value);
	void draw_inline_array(u32 value);
	void end_clause();

	RegisterFile registers_;
	DrawClause clause_;
	std::vector<DrawCall> draws_;
	bool in_begin_end_ = false;
	u32 invalid_primitive_count_ = 0;
	u32 reference_value_ = 0;
	bool reference_seen_ = false;
	u32 semaphore_offset_406e_ = 0;
	u32 semaphore_offset_4097_ = 0;
	u32 call_return_ = 0;
	bool call_active_ = false;
	std::vector<SyncEvent> sync_events_;
};

} // namespace cellforge::rsx
