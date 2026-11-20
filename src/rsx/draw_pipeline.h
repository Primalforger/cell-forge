#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "command_processor.h"
#include "diagnostics.h"
#include "shader_capture.h"
#include "transform_rate.h"
#include "vertex_data_state.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// Draw pipeline: the seam between the command processor and the vertex data.
//
// The command processor turns register writes into `DrawCall`s describing
// geometry, and the vertex data modules turn register state into addresses.
// Neither knows about the other, and until now nothing connected them. This is
// that connection: it feeds processor output through block assembly and address
// resolution to produce a draw a consumer can act on.
//
// Three inputs are supplied by the caller rather than decoded here, because the
// registers behind them are not modelled yet. Each is a real gap, not a
// convenience:
//
//   input_mask              which attributes the vertex program reads, from the
//                           vertex program metadata
//   frequency_divider_mask  per-attribute modulo, from the frequency divider
//                           operation register
//   register_values         which attributes have a constant register value,
//                           from the SET_VERTEX_DATA* registers
//
// One verified behaviour is worth calling out. RSXDrawCommands.cpp notes that
// "in immediate rendering mode, all vertex setup is ignored", observed with GT5:
// immediate draws bypass array pointers completely and fall back to
// fixed-function register defaults. So an immediate draw resolves to no blocks
// and no index buffer, however much vertex state the guest has set up.
//
// Inlined draws likewise carry their vertex data in the command itself, so they
// resolve to no memory blocks.
// --------------------------------------------------------------------------

// One draw range with the vertex data resolved as it stood at that range.
// A draw is resolved per range rather than as a whole because a modifier
// barrier part way through rebinds the buffers from there on: the ranges
// before it keep the old addresses. A draw with no barriers yields exactly one
// of these per range, all sharing the same addresses.
struct ResolvedRange
{
	u32 first = 0;
	u32 count = 0;
	// Where the vertex data lives. Empty when nothing resolved.
	std::vector<ResolvedBlock> blocks;
	// Index buffer, when the draw is indexed.
	std::optional<u32> index_array_ea;
	std::optional<u32> first_index_ea;
	// Per-attribute transform rate for this range, indexed by attribute. Decided
	// per range because whether a modulo wrap is necessary depends on where in
	// the buffer the range starts.
	std::array<TransformRate, kVertexAttributeCount> transform_rates{};
};

struct ResolvedDraw
{
	DrawCall draw;
	std::vector<ResolvedRange> ranges;
	// What changed in the vertex state since the previous draw was taken,
	// including any modifier barriers applied while resolving this one. The
	// reference uses these same flags to decide how much of a cached draw
	// survives a register write.
	u32 change_flags = 0;
};

class DrawPipeline
{
public:
	explicit DrawPipeline(const AddressContext& ctx);

	// Selects which resolved draw the diagnostic capture stops at. Zero keeps
	// the normal first-draw behavior.
	void set_capture_draw_index(u64 index)
	{
		capture_draw_index_ = index;
		if (index != 0) visible_draw_scan_enabled_ = false;
	}

	// Attributes the current vertex program reads. Bit per attribute. Written
	// through SET_VERTEX_ATTRIB_INPUT_MASK; the reference instead takes this
	// from the vertex program metadata, so both routes reach the same field.
	void set_input_mask(u32 mask) { submit(RegisterPair{ kRegVertexAttribInputMask, mask }); }
	u32 input_mask() const { return vertex_state_.input_mask; }

	// Per-attribute frequency-divider operation. Bit per attribute, written
	// through SET_FREQUENCY_DIVIDER_OPERATION.
	void set_frequency_divider_mask(u32 mask)
	{
		submit(RegisterPair{ kRegFrequencyDividerOperation, mask });
	}

	// Marks that attribute `index` has a constant register value.
	void set_register_value_present(u32 index, bool present);

	// Stages the array format for attribute `index`. This stands in for the
	// ARRAY_FORMAT register, whose number has not been verified yet; the
	// packing itself is already implemented in decode_vertex_array_format.
	void set_array_format(u32 index, const VertexArrayFormat& format);

	// Feeds one register write. Returns the vertex state change flags it
	// implied, which are also accumulated for the next resolved draw.
	u32 submit(const RegisterPair& pair);

	// Pulls the FIFO, interprets it, and resolves every draw it produced.
	// Returns the resolved draws and clears the accumulated change flags.
	std::vector<ResolvedDraw> run(FifoControl& fifo);

	// Resolves draws already pending in the processor.
	std::vector<ResolvedDraw> take_draws();

	// Consumes the most recent NV406E_SET_REFERENCE value, if one was seen.
	bool take_reference(u32& value) { return processor_.take_reference(value); }

	// Drains label writes and semaphore waits in command-stream order.
	std::vector<SyncEvent> take_sync_events() { return processor_.take_sync_events(); }

	// Resolves an arbitrary draw against the current vertex state. The
	// processor's own draws go through take_draws, but immediate draws cannot
	// be produced that way -- the processor does not model immediate mode yet --
	// and a backend replaying a cached draw needs the same resolution anyway.
	//
	// This is a pure query: it leaves the vertex state alone, so resolving the
	// same draw twice gives the same answer. Only take_draws commits, because
	// only it is walking the command stream in order.
	ResolvedDraw resolve(const DrawCall& draw) const;

	const VertexDataState& vertex_state() const { return vertex_state_; }
	const CommandProcessor& processor() const { return processor_; }
	const ShaderCapture& shader_capture() const { return shader_capture_; }
	const CommandTrace& command_trace() const { return command_trace_; }
	u32 invalid_primitive_count() const { return processor_.invalid_primitive_count(); }

	// Change flags accumulated since the last take.
	u32 pending_change_flags() const { return pending_flags_; }

private:
	VertexArrayInputs build_inputs(const VertexDataState& state) const;
	// Applies one deferred modifier to `state`, returning the change flag it
	// implies.
	static u32 apply_barrier(VertexDataState& state, const CommandBarrier& barrier);

	// Resolves `draw`, threading the vertex state through its ranges. When
	// `post_state` is given, the state left after the last barrier is written
	// back to it.
	//
	// The write-back is the whole point: a modifier written after a draw's final
	// vertex range cannot change that draw's own addresses, but the reference
	// still lands it in the real register file (draw_call.cpp
	// `execute_pipeline_dependencies` calls `REGS(ctx)->decode`), so the next
	// draw inherits it. `resolve` passes null because it is a query;
	// `take_draws` passes the pipeline's own state.
	ResolvedDraw resolve_internal(const DrawCall& draw, VertexDataState* post_state,
	                              bool capture_first_vertex_inputs = false,
	                              bool scan_visible_candidates = false) const;

	AddressContext ctx_;
	CommandProcessor processor_;
	CommandTrace command_trace_;
	mutable ShaderCapture shader_capture_;
	std::unique_ptr<ShaderCapture> epoch_capture_;
	u64 resolved_draw_index_ = 0;
	u64 capture_draw_index_ = 0;
	u32 shader_epoch_snapshots_ = 0;
	bool visible_draw_scan_enabled_ = true;
	u64 visible_candidate_tests_ = 0;
	u32 accounted_epoch_candidate_attempts_ = 0;
	VertexDataState vertex_state_;
	std::array<bool, kVertexAttributeCount> register_value_present_{};
	u32 pending_flags_ = 0;
};

} // namespace cellforge::rsx
