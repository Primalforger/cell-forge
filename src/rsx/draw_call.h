#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace cellforge::rsx {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ---------------------------------------------------------------------------
// Draw call state (roadmap #27 "Command translation").
//
// A game brackets each draw with NV4097_SET_BEGIN_END and, between the two,
// issues DRAW_ARRAYS / DRAW_INDEX_ARRAY / INLINE_ARRAY commands plus
// ARRAY_ELEMENT writes feeding an inlined vertex buffer. This models that
// state and the range bookkeeping that survives to a submitted draw.
//
// The interesting behaviour is range coalescing (NV47/FW/draw_call.cpp
// `draw_clause::append`): a draw is usually issued as many small ranges, and
// contiguous ones are merged back into one so the backend sees a single
// draw. Merging is not unconditional -- for adjacency-dependent primitives a
// primitive restart barrier has to be recorded at the seam, or the strip
// would silently run vertices together across a boundary the game intended
// to keep separate.
// ---------------------------------------------------------------------------

// CELL_GCM_PRIMITIVE_* (gcm_enums.h). The numbering is 1-based and sparse.
enum class PrimitiveType : u32
{
	points = 1,
	lines = 2,
	line_loop = 3,
	line_strip = 4,
	triangles = 5,
	triangle_strip = 6,
	triangle_fan = 7,
	quads = 8,
	quad_strip = 9,
	polygon = 10,
};

// Mirrors `to_primitive_type`: the valid set is the closed range 1..10, so
// anything outside it is rejected rather than clamped.
std::optional<PrimitiveType> to_primitive_type(u32 value);

// True when the primitive carries no adjacency, i.e. each vertex belongs to
// exactly one primitive. Strips, fans, loops and polygon do not, so vertices
// must not be shared across a range boundary (BufferUtils.cpp
// `is_primitive_disjointed`).
bool is_primitive_disjointed(PrimitiveType type);

enum class DrawCommand
{
	none,
	array,
	inlined_array,
	indexed,
};

// The subset of the reference's `command_barrier_type` that changes vertex
// data (NV47/FW/draw_call.inc.h). `transform_constant_*` are omitted: they
// concern the transform program, not vertex buffers.
enum class CommandBarrierType
{
	primitive_restart,
	vertex_base_modifier,
	index_base_modifier,
	vertex_array_offset_modifier,
};

// A deferred change to vertex data state, applied at `draw_id` rather than when
// the register was written.
struct CommandBarrier
{
	CommandBarrierType type = CommandBarrierType::primitive_restart;
	// Range index the change takes effect from. Ranges before it keep the old
	// value, which is the entire point: a game can rebind a vertex buffer part
	// way through a draw.
	u32 draw_id = 0;
	// Attribute index, for vertex_array_offset_modifier only.
	u32 index = 0;
	u32 arg0 = 0;
	u32 arg1 = 0;
};

struct DrawRange
{
	u32 first = 0;
	u32 count = 0;
};

// A completed draw, ready to hand to a renderer.
struct DrawCall
{
	PrimitiveType primitive = PrimitiveType::points;
	DrawCommand command = DrawCommand::none;
	std::vector<DrawRange> ranges;
	// Vertex offsets at which a primitive restart barrier must be honoured.
	std::vector<u32> barriers;
	// Vertex data changes deferred to a range, rather than applied when written.
	std::vector<CommandBarrier> command_barriers;
	// Inlined vertex data, byteswapped to host order.
	std::vector<u32> inline_vertices;
	bool immediate = false;
};

class DrawClause
{
public:
	// Starts a new clause for `primitive`, discarding any previous one.
	void reset(PrimitiveType primitive);

	// Adds a vertex/index range, merging it with the previous range when the
	// two are contiguous. Returns false when the range duplicates an existing
	// one, which RPCS3 reports as a botched instancing setup.
	bool append(u32 first, u32 count);

	// Appends one inlined vertex. The command is big-endian on the wire.
	void append_inline_vertex(u32 value);

	// Closes append mode. A clause with nothing in it draws nothing.
	void compile();

	bool empty() const { return ranges_.empty() && inline_vertices_.empty(); }

	PrimitiveType primitive() const { return primitive_; }
	DrawCommand command() const { return command_; }
	bool is_immediate_draw() const { return immediate_; }
	bool duplicate_request() const { return duplicate_request_; }

	void set_command(DrawCommand command) { command_ = command; }
	void set_immediate_draw(bool immediate) { immediate_ = immediate; }
	// Arms the primitive restart barrier consumed by the next append.
	void set_primitive_barrier_enable(bool enable) { barrier_enable_ = enable; }

	// Defers a vertex data change to the current range, mirroring
	// `push_draw_parameter_change` / `insert_command_barrier`.
	//
	// The behaviour is easy to get backwards. Outside a draw the reference
	// returns early, *before* the rollback, so the write takes effect
	// immediately and nothing is deferred -- this returns false to say exactly
	// that, and the caller must apply the value itself. Only inside a draw is
	// the register rolled back to the latch and the value reinserted as a
	// barrier, applying from `draw_id` onward so earlier ranges keep the old
	// value.
	//
	// If the current range already holds vertices, a new range is started so
	// the change has somewhere to take effect. Back-to-back modifiers reuse the
	// current range instead, so they do not each split the draw.
	bool insert_command_barrier(CommandBarrierType type, u32 arg0, u32 arg1, u32 index);

	// The barriers recorded for this clause, in insertion order.
	const std::vector<CommandBarrier>& command_barriers() const { return barriers_cmd_; }
	// The range a new barrier attaches to: the one currently being filled,
	// which is always the last. Computed rather than stored, because append can
	// insert a range mid-vector and a cached index would go stale.
	u32 current_range_index() const { return ranges_.empty() ? 0u : static_cast<u32>(ranges_.size() - 1); }

	DrawCall to_draw_call() const;

private:
	PrimitiveType primitive_ = PrimitiveType::points;
	DrawCommand command_ = DrawCommand::none;
	std::vector<DrawRange> ranges_;
	std::vector<u32> barriers_;
	std::vector<CommandBarrier> barriers_cmd_;
	std::vector<u32> inline_vertices_;
	bool immediate_ = false;
	bool barrier_enable_ = false;
	bool duplicate_request_ = false;
	bool compiled_ = false;
};

// Reverses the byte order of a 32-bit word (be_t<u32> -> u32).
u32 swap_be32(u32 value);

} // namespace cellforge::rsx
