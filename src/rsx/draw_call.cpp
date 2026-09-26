#include "draw_call.h"

namespace cellforge::rsx {

std::optional<PrimitiveType> to_primitive_type(u32 value)
{
	// The valid set is exactly 1..10; 0 is the END marker, not a type.
	if (value < 1 || value > 10)
	{
		return std::nullopt;
	}
	return static_cast<PrimitiveType>(value);
}

bool is_primitive_disjointed(PrimitiveType type)
{
	switch (type)
	{
	case PrimitiveType::line_loop:
	case PrimitiveType::line_strip:
	case PrimitiveType::polygon:
	case PrimitiveType::quad_strip:
	case PrimitiveType::triangle_fan:
	case PrimitiveType::triangle_strip:
		return false;
	default:
		return true;
	}
}

u32 swap_be32(u32 value)
{
	return ((value & 0x000000ffu) << 24) | ((value & 0x0000ff00u) << 8) | ((value & 0x00ff0000u) >> 8) | ((value & 0xff000000u) >> 24);
}

void DrawClause::reset(PrimitiveType primitive)
{
	primitive_ = primitive;
	command_ = DrawCommand::none;
	ranges_.clear();
	barriers_.clear();
	inline_vertices_.clear();
	immediate_ = false;
	barrier_enable_ = false;
	duplicate_request_ = false;
	compiled_ = false;
}

bool DrawClause::append(u32 first, u32 count)
{
	// The arm flag is consumed by whichever append happens next.
	const bool barrier_enable_flag = barrier_enable_;
	barrier_enable_ = false;

	if (!ranges_.empty())
	{
		DrawRange& last = ranges_.back();

		// A zero-count range is a placeholder left by an execution barrier;
		// fill it in rather than emitting a degenerate draw.
		if (last.count == 0)
		{
			last.first = first;
			last.count = count;
			return true;
		}

		if (last.first + last.count == first)
		{
			// Contiguous: merge. For adjacency-dependent primitives the seam
			// needs a restart barrier, or the strip would join the two
			// segments across a boundary the game meant to keep apart.
			if (!is_primitive_disjointed(primitive_) && barrier_enable_flag)
			{
				barriers_.push_back(first);
			}
			last.count += count;
			return true;
		}

		// Keep ranges ordered by start offset, and reject exact duplicates.
		for (size_t i = 0; i < ranges_.size(); ++i)
		{
			if (ranges_[i].first == first && ranges_[i].count == count)
			{
				duplicate_request_ = true;
				return false;
			}
			if (ranges_[i].first > first)
			{
				ranges_.insert(ranges_.begin() + static_cast<ptrdiff_t>(i), DrawRange{first, count});
				return true;
			}
		}
	}

	ranges_.push_back(DrawRange{first, count});
	return true;
}

void DrawClause::append_inline_vertex(u32 value)
{
	inline_vertices_.push_back(swap_be32(value));
}

void DrawClause::compile()
{
	compiled_ = true;
	barrier_enable_ = false;
}

DrawCall DrawClause::to_draw_call() const
{
	DrawCall call;
	call.primitive = primitive_;
	call.command = command_;
	call.ranges = ranges_;
	call.barriers = barriers_;
	call.inline_vertices = inline_vertices_;
	call.immediate = immediate_;
	return call;
}

} // namespace cellforge::rsx
