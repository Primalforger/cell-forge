#include "draw_pipeline.h"

#include <cstdlib>

namespace cellforge::rsx {
namespace {
constexpr u32 kMaximumShaderEpochSnapshots = 64;
}

DrawPipeline::DrawPipeline(const AddressContext& ctx) : ctx_(ctx)
{
	if (const char* value = std::getenv("CELLFORGE_CAPTURE_DRAW"))
	{
		char* end = nullptr;
		const unsigned long long index = std::strtoull(value, &end, 0);
		if (end != value && *end == '\0')
		{
			set_capture_draw_index(index);
		}
	}
}

void DrawPipeline::set_register_value_present(u32 index, bool present)
{
	if (index < kVertexAttributeCount)
	{
		register_value_present_[index] = present;
	}
}

void DrawPipeline::set_array_format(u32 index, const VertexArrayFormat& format)
{
	if (index < kVertexAttributeCount)
	{
		// Routed through the register so the ARRAY_FORMAT decode is the thing
		// under test, rather than a direct poke at the state.
		submit(RegisterPair{ kRegVertexDataArrayFormat + index * 4u, pack_vertex_array_format(format) });
	}
}

u32 DrawPipeline::submit(const RegisterPair& pair)
{
	command_trace_.record(pair);

	// The three modifier registers behave differently depending on whether a
	// draw is in progress. Inside one, the reference rolls the register back and
	// defers the change to the current range, so the change flag is raised only
	// when that barrier is applied during resolution. Outside one it returns
	// before the rollback, so the value applies immediately, exactly as it did
	// before barriers existed.
	if (is_modifier_register(pair.reg))
	{
		// A clause with nothing in it yet cannot defer anything, so this is the
		// "apply now" case even though we are inside BEGIN/END.
		const bool deferrable = processor_.in_begin_end() && !processor_.clause().empty();
		u32 flags = 0;
		if (!deferrable)
		{
			flags = vertex_state_.write_register(pair.reg, pair.value);
			pending_flags_ |= flags;
		}
		processor_.submit(pair);
		return flags;
	}

	// A vertex data register write updates the vertex state and reports what it
	// invalidated. Other registers go straight to the command processor.
	const u32 flags = vertex_state_.write_register(pair.reg, pair.value);
	pending_flags_ |= flags;

	processor_.submit(pair);
	return flags;
}

VertexArrayInputs DrawPipeline::build_inputs(const VertexDataState& state) const
{
	VertexArrayInputs inputs;
	inputs.arrays = state.arrays;
	inputs.input_mask = state.input_mask;
	inputs.frequency_divider_mask = state.frequency_divider_mask;
	inputs.has_register_value = register_value_present_;
	for (u32 index = 0; index < kVertexAttributeCount; ++index)
	{
		if (state.register_attributes[index].present)
		{
			inputs.has_register_value[index] = true;
		}
	}
	return inputs;
}

u32 DrawPipeline::apply_barrier(VertexDataState& state, const CommandBarrier& barrier)
{
	switch (barrier.type)
	{
	case CommandBarrierType::vertex_base_modifier:
		state.base_offset = barrier.arg0;
		return vertex_base_changed;
	case CommandBarrierType::index_base_modifier:
		state.index_base = barrier.arg0;
		return index_base_changed;
	case CommandBarrierType::vertex_array_offset_modifier:
		if (barrier.index < kVertexAttributeCount)
		{
			state.arrays[barrier.index].offset = barrier.arg0;
		}
		return vertex_arrays_changed;
	case CommandBarrierType::primitive_restart:
		// A primitive restart changes no vertex data.
		return 0;
	}
	return 0;
}

ResolvedDraw DrawPipeline::resolve(const DrawCall& draw) const
{
	return resolve_internal(draw, nullptr);
}

ResolvedDraw DrawPipeline::resolve_internal(const DrawCall& draw, VertexDataState* post_state,
                                            bool capture_first_vertex_inputs,
                                            bool scan_visible_candidates) const
{
	ResolvedDraw out;
	out.draw = draw;
	out.change_flags = pending_flags_;

	// Immediate rendering ignores all vertex setup, and an inlined draw carries
	// its own vertex data, so neither reads from memory. Neither can hold a
	// deferred modifier either: a modifier is only deferred when the clause is
	// non-empty, and these draws have no ranges to defer against, so the state
	// has already moved by the time we get here.
	if (draw.immediate || draw.command == DrawCommand::inlined_array)
	{
		return out;
	}

	const bool indexed = draw.command == DrawCommand::indexed;

	// State is threaded through the ranges in order, so a barrier takes effect
	// from its own range onward and leaves the earlier ones alone.
	VertexDataState state = vertex_state_;
	u32 flags = pending_flags_;
	size_t next_barrier = 0;

	for (size_t r = 0; r < draw.ranges.size(); ++r)
	{
		const DrawRange& range = draw.ranges[r];

		// Consume every barrier due at or before this range. A barrier on an
		// empty trailing range still applies: the reference attaches it to
		// current_range_index, and a change after the last vertex governs
		// whatever the game draws next.
		while (next_barrier < draw.command_barriers.size() &&
		       draw.command_barriers[next_barrier].draw_id <= r)
		{
			flags |= apply_barrier(state, draw.command_barriers[next_barrier]);
			++next_barrier;
		}

		ResolvedRange resolved;
		resolved.first = range.first;
		resolved.count = range.count;

		const auto layout = assemble_interleaved_blocks(build_inputs(state), false);
		const auto addrs = resolve_draw_addresses(state, layout, range.count, range.first, indexed, ctx_);
		if (capture_first_vertex_inputs && out.ranges.empty())
		{
			shader_capture_.capture_first_vertex_inputs(ctx_, state, layout, addrs.blocks,
			                                             range.first, range.count, indexed);
		}
		if (scan_visible_candidates && out.ranges.empty())
		{
			if (epoch_capture_ && !epoch_capture_->attempted_first_vertex_inputs())
			{
				epoch_capture_->capture_first_vertex_inputs(ctx_, state, layout, addrs.blocks,
				                                            range.first, range.count, indexed, false, true);
			}
			else if (epoch_capture_)
			{
				epoch_capture_->try_visible_draw_candidate(ctx_, state, layout, addrs.blocks,
				                                         range.first, range.count, draw.primitive,
				                                         draw.command, indexed);
			}
			if (epoch_capture_ && epoch_capture_->has_frame_coverage())
			{
				epoch_capture_->render_first_cpu_frame();
				epoch_capture_->finish_visible_draw_scan();
				shader_capture_.adopt_visible_candidate(*epoch_capture_, resolved_draw_index_);
			}
		}

		resolved.blocks = addrs.blocks;
		resolved.index_array_ea = addrs.index_array_ea;
		resolved.first_index_ea = addrs.first_index_ea;

		// The transform rate is per attribute and per range: whether a modulo
		// wrap is actually needed depends on where in the buffer the range sits,
		// so this cannot be decided once for the whole draw.
		for (const InterleavedBlock& block : layout.blocks)
		{
			for (const InterleavedLocation& loc : block.locations)
			{
				if (loc.index < kVertexAttributeCount)
				{
					resolved.transform_rates[loc.index] = resolve_transform_rate(
					    state.arrays[loc.index].format.frequency, loc.modulo, range.first, range.count);
				}
			}
		}

		// A zero-count range is the placeholder a barrier leaves behind for the
		// vertices that follow it. If the draw ended without any, there is
		// nothing to resolve, but the barrier still counted above.
		if (range.count != 0)
		{
			out.ranges.push_back(std::move(resolved));
		}
	}

	// Barriers past the last range cannot affect this draw's own addresses, but
	// they do land in the register file, so whatever the game draws next
	// inherits them. They still count as a change, and the caller is handed the
	// resulting state so the next draw resolves against it.
	while (next_barrier < draw.command_barriers.size())
	{
		flags |= apply_barrier(state, draw.command_barriers[next_barrier]);
		++next_barrier;
	}

	out.change_flags = flags;
	if (post_state)
	{
		// Only the barriers moved anything, so this writes back their effect and
		// nothing else.
		*post_state = state;
	}
	return out;
}

std::vector<ResolvedDraw> DrawPipeline::take_draws()
{
	std::vector<ResolvedDraw> out;
	for (const DrawCall& draw : processor_.take_draws())
	{
		// Committed here, in stream order: a modifier that trailed the draw's
		// last vertex range has to be in place before the next draw resolves.
		out.push_back(resolve_internal(draw, &vertex_state_));
	}
	// The flags describe the transition into this batch, so they do not carry
	// over to the next one.
	pending_flags_ = 0;
	return out;
}

std::vector<ResolvedDraw> DrawPipeline::run(FifoControl& fifo)
{
	// Route every pair through this pipeline's submit rather than
	// CommandProcessor::run. The processor owns only draw bracketing; the
	// vertex data registers live here, so calling the processor's own run would
	// decode the draw commands while silently leaving the vertex state at its
	// defaults.
	RegisterPair pair;
	std::vector<ResolvedDraw> out;
	while (processor_.next(fifo, pair))
	{
		shader_capture_.observe(pair);
		if (epoch_capture_)
		{
			epoch_capture_->observe(pair);
		}
		submit(pair);
		if (processor_.has_pending_draws())
		{
			auto completed = processor_.take_draws();
			if (!completed.empty())
			{
				// Resolve each completed draw before consuming later register
				// writes. This preserves the vertex-array state that was active
				// when the guest issued the draw.
				for (const DrawCall& draw : completed)
				{
					if (resolved_draw_index_ == capture_draw_index_)
					{
						shader_capture_.capture_first_draw(ctx_, &draw);
					}
					const bool capture_vertex_inputs = resolved_draw_index_ == capture_draw_index_;
					bool epoch_started = false;
					if (!epoch_capture_ && visible_draw_scan_enabled_)
					{
						epoch_capture_ = std::make_unique<ShaderCapture>(shader_capture_);
						epoch_capture_->reset_draw_snapshot();
						++shader_epoch_snapshots_;
						epoch_started = true;
					}
					else if (epoch_capture_ && visible_draw_scan_enabled_ &&
					         !epoch_capture_->shader_state_stable_after_first_draw())
					{
						if (epoch_capture_->shader_state_semantics_unchanged())
						{
							epoch_capture_->acknowledge_unchanged_shader_writes();
						}
						else if (shader_epoch_snapshots_ >= kMaximumShaderEpochSnapshots)
						{
							visible_draw_scan_enabled_ = false;
						}
						else
						{
							visible_candidate_tests_ += epoch_capture_->candidate_attempts() - accounted_epoch_candidate_attempts_;
							accounted_epoch_candidate_attempts_ = 0;
							epoch_capture_->reset_draw_snapshot();
							++shader_epoch_snapshots_;
							epoch_started = true;
						}
					}
					if (visible_draw_scan_enabled_ && epoch_capture_)
					{
						epoch_capture_->capture_first_draw(ctx_, &draw, true);
					}
					out.push_back(resolve_internal(draw, &vertex_state_, capture_vertex_inputs,
					                               visible_draw_scan_enabled_));
					if (epoch_started && epoch_capture_)
					{
						const ResolvedRange* range = out.back().ranges.empty() ? nullptr : &out.back().ranges.front();
						shader_capture_.record_shader_epoch(*epoch_capture_, resolved_draw_index_,
						                                     range ? range->first : 0,
						                                     range ? range->count : 0,
						                                     range ? std::span<const ResolvedBlock>(range->blocks)
						                                           : std::span<const ResolvedBlock>{});
					}
					if (shader_capture_.has_visible_candidate()) visible_draw_scan_enabled_ = false;
					++resolved_draw_index_;
				}
				pending_flags_ = 0;
			}
		}
	}
	auto completed = processor_.take_draws();
	if (!completed.empty())
	{
		for (const DrawCall& draw : completed)
		{
			if (resolved_draw_index_ == capture_draw_index_)
			{
				shader_capture_.capture_first_draw(ctx_, &draw);
			}
			const bool capture_vertex_inputs = resolved_draw_index_ == capture_draw_index_;
			bool epoch_started = false;
			if (!epoch_capture_ && visible_draw_scan_enabled_)
			{
				epoch_capture_ = std::make_unique<ShaderCapture>(shader_capture_);
				epoch_capture_->reset_draw_snapshot();
				++shader_epoch_snapshots_;
				epoch_started = true;
			}
			else if (epoch_capture_ && visible_draw_scan_enabled_ &&
			         !epoch_capture_->shader_state_stable_after_first_draw())
			{
				if (epoch_capture_->shader_state_semantics_unchanged())
				{
					epoch_capture_->acknowledge_unchanged_shader_writes();
				}
				else if (shader_epoch_snapshots_ >= kMaximumShaderEpochSnapshots)
				{
					visible_draw_scan_enabled_ = false;
				}
				else
				{
					visible_candidate_tests_ += epoch_capture_->candidate_attempts() - accounted_epoch_candidate_attempts_;
					accounted_epoch_candidate_attempts_ = 0;
					epoch_capture_->reset_draw_snapshot();
					++shader_epoch_snapshots_;
					epoch_started = true;
				}
			}
			if (visible_draw_scan_enabled_ && epoch_capture_)
			{
				epoch_capture_->capture_first_draw(ctx_, &draw, true);
			}
			out.push_back(resolve_internal(draw, &vertex_state_, capture_vertex_inputs,
			                               visible_draw_scan_enabled_));
			if (epoch_started && epoch_capture_)
			{
				const ResolvedRange* range = out.back().ranges.empty() ? nullptr : &out.back().ranges.front();
				shader_capture_.record_shader_epoch(*epoch_capture_, resolved_draw_index_,
				                                     range ? range->first : 0,
				                                     range ? range->count : 0,
				                                     range ? std::span<const ResolvedBlock>(range->blocks)
				                                           : std::span<const ResolvedBlock>{});
			}
			if (shader_capture_.has_visible_candidate()) visible_draw_scan_enabled_ = false;
			++resolved_draw_index_;
		}
		pending_flags_ = 0;
	}
	pending_flags_ = 0;
	if (epoch_capture_)
	{
		visible_candidate_tests_ += epoch_capture_->candidate_attempts() - accounted_epoch_candidate_attempts_;
		accounted_epoch_candidate_attempts_ = epoch_capture_->candidate_attempts();
	}
	shader_capture_.set_epoch_scan_summary(shader_epoch_snapshots_, visible_candidate_tests_,
	                                      !visible_draw_scan_enabled_ && !shader_capture_.has_visible_candidate());
	shader_capture_.finish_visible_draw_scan();
	return out;
}

} // namespace cellforge::rsx
