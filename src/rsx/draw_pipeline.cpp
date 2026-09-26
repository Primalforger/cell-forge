#include "draw_pipeline.h"

namespace cellforge::rsx {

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
		submit(RegisterPair{ kRegVertexDataArrayFormat + index, pack_vertex_array_format(format) });
	}
}

u32 DrawPipeline::submit(const RegisterPair& pair)
{
	// A vertex data register write updates the vertex state and reports what it
	// invalidated. Other registers go straight to the command processor.
	const u32 flags = vertex_state_.write_register(pair.reg, pair.value);
	pending_flags_ |= flags;

	processor_.submit(pair);
	return flags;
}

VertexArrayInputs DrawPipeline::build_inputs() const
{
	VertexArrayInputs inputs;
	inputs.arrays = vertex_state_.arrays;
	inputs.input_mask = vertex_state_.input_mask;
	inputs.frequency_divider_mask = vertex_state_.frequency_divider_mask;
	inputs.has_register_value = register_value_present_;
	return inputs;
}

ResolvedDraw DrawPipeline::resolve(const DrawCall& draw) const
{
	ResolvedDraw out;
	out.draw = draw;
	out.change_flags = pending_flags_;

	// Immediate rendering ignores all vertex setup, and an inlined draw carries
	// its own vertex data, so neither reads from memory.
	if (draw.immediate || draw.command == DrawCommand::inlined_array)
	{
		return out;
	}

	const auto layout = assemble_interleaved_blocks(build_inputs(), false);

	// The vertex count bounds every block's size. An indexed draw covers its
	// index range; an array draw covers its vertex ranges.
	u32 vertex_count = 0;
	for (const DrawRange& range : draw.ranges)
	{
		vertex_count += range.count;
	}

	const bool indexed = draw.command == DrawCommand::indexed;
	const auto addrs = resolve_draw_addresses(vertex_state_, layout, vertex_count, indexed, ctx_);

	out.blocks = addrs.blocks;
	out.index_array_ea = addrs.index_array_ea;
	out.first_index_ea = addrs.first_index_ea;
	return out;
}

std::vector<ResolvedDraw> DrawPipeline::take_draws()
{
	std::vector<ResolvedDraw> out;
	for (const DrawCall& draw : processor_.take_draws())
	{
		out.push_back(resolve(draw));
	}
	// The flags describe the transition into this batch, so they do not carry
	// over to the next one.
	pending_flags_ = 0;
	return out;
}

std::vector<ResolvedDraw> DrawPipeline::run(FifoControl& fifo)
{
	processor_.run(fifo);
	return take_draws();
}

} // namespace cellforge::rsx
