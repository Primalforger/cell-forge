#include "diagnostics.h"

#include "draw_pipeline.h"

#include <chrono>
#include <iomanip>
#include <iterator>
#include <sstream>

namespace cellforge::rsx {

namespace {

constexpr const char* kPrimitiveNames[] = {
	"invalid", "points", "lines", "line_loop", "line_strip", "triangles",
	"triangle_strip", "triangle_fan", "quads", "quad_strip", "polygon",
};

constexpr const char* kCommandNames[] = {"none", "array", "inlined_array", "indexed"};

std::size_t command_index(DrawCommand command)
{
	const auto value = static_cast<std::size_t>(command);
	return value < std::size(kCommandNames) ? value : 0;
}

std::string hex32(u32 value)
{
	std::ostringstream out;
	out << "0x" << std::hex << value;
	return out.str();
}

} // namespace

CommandTrace::CommandTrace(std::size_t capacity)
	: capacity_(capacity)
{
	if (capacity_ != 0)
	{
		entries_.reserve(capacity_);
	}
}

void CommandTrace::record(const RegisterPair& pair)
{
	CommandTraceEntry entry;
	entry.sequence = total_entries_;
	entry.reg = pair.reg;
	entry.value = pair.value;
	entry.packet_start_reg = pair.packet_start_reg;
	entry.packet_index = pair.packet_index;
	entry.packet_count = pair.packet_count;
	entry.packet_increment = pair.packet_increment;
	++total_entries_;

	if (capacity_ == 0)
	{
		return;
	}
	if (entries_.size() < capacity_)
	{
		entries_.push_back(entry);
		return;
	}
	entries_[next_] = entry;
	next_ = (next_ + 1) % capacity_;
}

void CommandTrace::clear()
{
	entries_.clear();
	next_ = 0;
	total_entries_ = 0;
}

std::string CommandTrace::to_json() const
{
	std::ostringstream out;
	out << "{\"schema\":1,\"capacity\":" << capacity_ << ",\"total_entries\":" << total_entries_
	    << ",\"dropped_entries\":" << dropped_entries() << ",\"truncated\":"
	    << (truncated() ? "true" : "false") << ",\"entries\":[";

	const std::size_t start = entries_.size() == capacity_ && capacity_ != 0 ? next_ : 0;
	for (std::size_t i = 0; i < entries_.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		const CommandTraceEntry& entry = entries_[(start + i) % entries_.size()];
		out << "{\"sequence\":" << entry.sequence << ",\"reg\":\"" << hex32(entry.reg)
		    << "\",\"value\":\"" << hex32(entry.value) << "\",\"packet_start_reg\":\""
		    << hex32(entry.packet_start_reg) << "\",\"packet_index\":" << entry.packet_index
		    << ",\"packet_count\":" << entry.packet_count << ",\"packet_increment\":"
		    << (entry.packet_increment ? "true" : "false") << '}';
	}
	out << "]}";
	return out.str();
}

void DrawStatistics::observe(const ResolvedDraw& draw, u64 draw_index_values, u64 draw_vertex_bytes)
{
	++draw_calls;
	const auto primitive = static_cast<std::size_t>(draw.draw.primitive);
	if (primitive < primitive_counts.size())
	{
		++primitive_counts[primitive];
	}
	++command_counts[command_index(draw.draw.command)];

	ranges += draw.ranges.size();
	if (draw.ranges.empty())
	{
		++draws_without_ranges;
	}
	for (const ResolvedRange& range : draw.ranges)
	{
		vertices += range.count;
	}
	index_values += draw_index_values;
	vertex_bytes += draw_vertex_bytes;
}

void DrawStatistics::clear()
{
	*this = DrawStatistics{};
}

void FrameTiming::begin(u64 host_ns)
{
	clear();
	run_start_ns_ = host_ns;
	run_end_ns_ = host_ns;
}

void FrameTiming::record_flip(u64 host_ns, u64 guest_ns)
{
	++flip_count_;
	if (flip_count_ == 1)
	{
		first_flip_ns_ = host_ns;
		first_flip_guest_ns_ = guest_ns;
	}
	else if (host_ns >= last_flip_ns_)
	{
		const u64 gap = host_ns - last_flip_ns_;
		if (gap > max_gap_ns_)
		{
			max_gap_ns_ = gap;
		}
	}
	last_flip_ns_ = host_ns;
	last_flip_guest_ns_ = guest_ns;
}

void FrameTiming::finish(u64 host_ns)
{
	run_end_ns_ = host_ns;
}

void FrameTiming::clear()
{
	*this = FrameTiming{};
}

u64 FrameTiming::average_gap_ns() const
{
	if (flip_count_ < 2 || last_flip_ns_ < first_flip_ns_)
	{
		return 0;
	}
	return (last_flip_ns_ - first_flip_ns_) / (flip_count_ - 1);
}

u64 host_now_ns()
{
	const auto now = std::chrono::steady_clock::now().time_since_epoch();
	return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

std::string to_rsx_stats_json(const DrawStatistics& stats, const FrameTiming& timing,
                              u64 invalid_primitives, std::size_t trace_capacity,
                              u64 trace_total_entries, u64 trace_dropped_entries)
{
	std::ostringstream out;
	out << "{\"schema\":1"
	    << ",\"draw_calls\":" << stats.draw_calls
	    << ",\"ranges\":" << stats.ranges
	    << ",\"vertices\":" << stats.vertices
	    << ",\"index_values\":" << stats.index_values
	    << ",\"vertex_bytes\":" << stats.vertex_bytes
	    << ",\"draws_without_ranges\":" << stats.draws_without_ranges
	    << ",\"invalid_primitives\":" << invalid_primitives
	    << ",\"command_trace\":{\"capacity\":" << trace_capacity
	    << ",\"total_entries\":" << trace_total_entries
	    << ",\"dropped_entries\":" << trace_dropped_entries
	    << ",\"truncated\":" << (trace_dropped_entries != 0 ? "true" : "false") << '}'
	    << ",\"by_command\":{";
	for (std::size_t i = 0; i < stats.command_counts.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << kCommandNames[i] << "\":" << stats.command_counts[i];
	}
	out << "},\"by_primitive\":{";
	for (std::size_t i = 0; i < stats.primitive_counts.size(); ++i)
	{
		if (i != 0)
		{
			out << ',';
		}
		out << '"' << kPrimitiveNames[i] << "\":" << stats.primitive_counts[i];
	}
	out << "},\"frames\":{\"flip_count\":" << timing.flip_count()
	    << ",\"run_ns\":" << timing.run_ns()
	    << ",\"first_flip_ns\":" << timing.first_flip_ns()
	    << ",\"last_flip_ns\":" << timing.last_flip_ns()
	    << ",\"max_gap_ns\":" << timing.max_gap_ns()
	    << ",\"average_gap_ns\":" << timing.average_gap_ns()
	    << ",\"first_flip_guest_ns\":" << timing.first_flip_guest_ns()
	    << ",\"last_flip_guest_ns\":" << timing.last_flip_guest_ns()
	    << ",\"run_ms\":" << std::fixed << std::setprecision(3)
	    << (static_cast<double>(timing.run_ns()) / 1'000'000.0)
	    << ",\"average_gap_ms\":" << std::fixed << std::setprecision(3)
	    << (static_cast<double>(timing.average_gap_ns()) / 1'000'000.0) << "}}";
	return out.str();
}

} // namespace cellforge::rsx
