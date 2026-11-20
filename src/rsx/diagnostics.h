#pragma once

#include "draw_call.h"
#include "fifo.h"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace cellforge::rsx {

struct ResolvedDraw;

// One register write seen by the command processor, kept for debugging.
// `sequence` is global across the run; the ring keeps the most recent entries.
struct CommandTraceEntry
{
	u64 sequence = 0;
	u32 reg = 0;
	u32 value = 0;
	u32 packet_start_reg = 0;
	u32 packet_index = 0;
	u32 packet_count = 0;
	bool packet_increment = true;
};

// Bounded command trace. Recording is always safe; callers decide whether to
// write the JSON. Once full, the oldest entry is replaced so the trace always
// shows the most recent commands that led to a failure.
class CommandTrace
{
public:
	explicit CommandTrace(std::size_t capacity = 4096);

	void record(const RegisterPair& pair);
	void clear();

	std::size_t capacity() const { return capacity_; }
	std::size_t size() const { return entries_.size(); }
	u64 total_entries() const { return total_entries_; }
	u64 dropped_entries() const { return total_entries_ - entries_.size(); }
	bool truncated() const { return dropped_entries() != 0; }

	std::string to_json() const;

private:
	std::vector<CommandTraceEntry> entries_;
	std::size_t capacity_ = 0;
	std::size_t next_ = 0;
	u64 total_entries_ = 0;
};

// Aggregate draw statistics derived from resolved draws. Vertex bytes and
// index values are supplied by the caller because only it knows whether the
// referenced guest memory is valid.
struct DrawStatistics
{
	u64 draw_calls = 0;
	u64 ranges = 0;
	u64 vertices = 0;
	u64 index_values = 0;
	u64 vertex_bytes = 0;
	u64 draws_without_ranges = 0;
	std::array<u64, 11> primitive_counts{};
	std::array<u64, 4> command_counts{};

	void observe(const ResolvedDraw& draw, u64 draw_index_values, u64 draw_vertex_bytes);
	void clear();
};

// Host-side frame timing around guest flip completions. Timestamps are supplied
// explicitly so tests can pin them; the kernel feeds steady-clock values.
class FrameTiming
{
public:
	void begin(u64 host_ns);
	void record_flip(u64 host_ns, u64 guest_ns);
	void finish(u64 host_ns);
	void clear();

	u64 flip_count() const { return flip_count_; }
	u64 run_ns() const { return run_end_ns_ >= run_start_ns_ ? run_end_ns_ - run_start_ns_ : 0; }
	u64 first_flip_ns() const { return first_flip_ns_; }
	u64 last_flip_ns() const { return last_flip_ns_; }
	u64 max_gap_ns() const { return max_gap_ns_; }
	u64 first_flip_guest_ns() const { return first_flip_guest_ns_; }
	u64 last_flip_guest_ns() const { return last_flip_guest_ns_; }
	u64 average_gap_ns() const;

private:
	u64 run_start_ns_ = 0;
	u64 run_end_ns_ = 0;
	u64 flip_count_ = 0;
	u64 first_flip_ns_ = 0;
	u64 last_flip_ns_ = 0;
	u64 max_gap_ns_ = 0;
	u64 first_flip_guest_ns_ = 0;
	u64 last_flip_guest_ns_ = 0;
};

// Wall-clock helper used by the kernel. Kept here so diagnostics have one
// definition of "now" and tests can bypass it entirely.
u64 host_now_ns();

// Builds the `--rsx-stats` JSON object. `trace_capacity` is included so a
// consumer can tell whether the trace was truncated by the ring or by the run.
std::string to_rsx_stats_json(const DrawStatistics& stats, const FrameTiming& timing,
                              u64 invalid_primitives, std::size_t trace_capacity,
                              u64 trace_total_entries, u64 trace_dropped_entries);

} // namespace cellforge::rsx
