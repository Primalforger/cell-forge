#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace cellforge::rsx {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ---------------------------------------------------------------------------
// The RSX command FIFO (RPCS3 `Emu/RSX/RSXFIFO.{h,cpp}`).
//
// The PPU writes NV40-style register commands into a 16 MiB DMA window and
// advances a PUT pointer; the "puller" (the RSX thread) consumes them from a
// GET pointer. Both pointers are 32-bit offsets into that window, big-endian,
// and the window wraps -- a packet is allowed to straddle the end.
//
// The FIFO is modelled here without any GPU attached: it decodes command
// words into (register, value) pairs and reports the internal control words
// the hardware signals through the same channel. That is the part every
// consumer depends on, and the part a test can pin down without a renderer.
// ---------------------------------------------------------------------------

// Internal words the puller reports in place of a (register, value) pair.
inline constexpr u32 kFifoNop = 0xbabef1f4;            // zero-length packet
inline constexpr u32 kFifoEmpty = 0xdeadf1f0;          // PUT == GET
inline constexpr u32 kFifoBusy = 0xbabef1f0;            // puller busy
inline constexpr u32 kFifoError = 0xdeadbeef;          // malformed command
inline constexpr u32 kFifoPacketBegin = 0xf1f0;        // packet start marker
inline constexpr u32 kFifoDisabledCommand = 0xf1f4;    // command while disabled
inline constexpr u32 kFifoDrawBarrier = 0xf1f8;        // draw barrier

// Command-word field masks (RPCS3 `Emu/RSX/gcm_enums.h`).
inline constexpr u32 kMethodNonMethodCmdMask = 0xa0030003;
inline constexpr u32 kMethodOldJumpCmdMask = 0xe0000003;
inline constexpr u32 kMethodOldJumpCmd = 0x20000000;
inline constexpr u32 kMethodOldJumpOffsetMask = 0x1ffffffc;
inline constexpr u32 kMethodNewJumpCmdMask = 0xe0000003;
inline constexpr u32 kMethodNewJumpCmd = 0x00000001;
inline constexpr u32 kMethodNewJumpOffsetMask = 0xfffffffc;
inline constexpr u32 kMethodCallCmdMask = 0x00000003;
inline constexpr u32 kMethodCallCmd = 0x00000002;
inline constexpr u32 kMethodCallOffsetMask = 0x1ffffffc;
inline constexpr u32 kMethodReturnMask = 0xffff0003;
inline constexpr u32 kMethodReturnCmd = 0x00020000;
inline constexpr u32 kMethodNonIncrementCmdMask = 0xe0030003;
inline constexpr u32 kMethodNonIncrementCmd = 0x40000000;

// The RSX DMA window: 16 MiB, addressed by a 32-bit wrapping offset.
inline constexpr u32 kDmaWindowSize = 0x01000000u;

// One decoded FIFO entry. `reg` is either a real register offset (low 16 bits,
// 4-byte aligned) or one of the `kFifo*` control words.
struct RegisterPair
{
	u32 reg = 0;
	u32 value = 0;
	// FIFO upload context. Directly constructed register writes leave this
	// unset; decoded entries retain the packet shape needed by shader uploads.
	u32 packet_start_reg = 0;
	u32 packet_index = 0;
	u32 packet_count = 0;
	bool packet_increment = true;

	void set(u32 r, u32 v)
	{
		reg = r;
		value = v;
	}
};

enum class FifoState : u8
{
	running = 0,
	empty = 1,     // PUT == GET
	spinning = 2,  // puller re-reads its own address (guest sync idiom)
	nop = 3,       // processing a NOP command
	lock_wait = 4, // blocked on a lock acquire
	paused = 5,    // halted externally
};

// The FIFO ring: a DMA window plus the PUT/GET cursors that index it.
class FifoControl
{
public:
	FifoControl();

	// ---- guest (PPU) side: write commands into the window ----------------

	// Appends one 32-bit command word at PUT and advances PUT by 4.
	// Wraps at the end of the DMA window.
	void push(u32 command);

	// Appends `count` words, wrapping as needed.
	void push_array(const u32* commands, std::size_t count);

	u32 put() const { return put_; }
	u32 get() const { return get_; }

	// The guest stages words anywhere in the mapped window and then advertises
	// how far it wrote; a packet that straddles the window end is only visible
	// once PUT is past the wrap. This models the guest's write to the PUT
	// control register (`m_ctrl->put` in RPCS3) and is the real producer path,
	// not a test hook -- `push` is the convenience form for callers that have
	// no window mapping of their own.
	void set_put(u32 put);

	// Raw window access (the guest maps the window at 0x0e000000).
	bool window_valid(u32 offset, u32 size) const;
	u8* window_ptr(u32 offset) { return dma_.get() + (offset & kDmaWindowMask); }

	// ---- puller side ----------------------------------------------------

	// Reads the next entry. `data` is filled with a register pair, or with a
	// `kFifo*` control word in `reg` when the FIFO cannot yield a real pair
	// (empty, or a malformed command).
	void read(RegisterPair& data);

	// True when at least one whole word is available to read.
	bool has_data() const { return get_ != put_; }

	// Number of argument words still owed for the packet being decoded.
	u32 remaining_commands() const { return remaining_; }

	// The last command word consumed, for diagnostics.
	u32 last_command() const { return command_; }

	// Discards a partially decoded packet (the puller gave up on it).
	void abort() { remaining_ = 0; }

	// Advances GET past `count` arguments of the current packet, returning
	// true only when the whole batch was available. Used to batch methods
	// that do not need their values individually.
	bool skip_methods(u32 count);

	// Puller execution state, for the renderer's wait logic.
	FifoState state() const { return state_; }
	void set_state(FifoState s) { state_ = s; }

	// Guest-visible status word (`read_put` in RPCS3): the region the guest
	// polls to see whether the puller has caught up.
	u32 read_put() const { return put_; }

	// Forces GET (the guest's "rewind"/recovery hook, `set_get` in RPCS3).
	// Used by the recovery path after a FIFO_ERROR.
	//
	// When `spin_command` is non-zero *and* the puller is already parked on
	// `get`, this arms a one-shot sentinel check instead of moving GET: the
	// puller will report itself empty while that word still holds
	// `spin_command`, and resume as soon as the guest overwrites it. That is
	// the guest's standard "wait for the GPU" idiom. Passing 0 (or naming an
	// address the puller is not on) moves GET as usual.
	void set_get(u32 get, u32 spin_command = 0);

	// True while a spin sentinel is armed and the puller is parked on it.
	bool spinning() const { return state_ == FifoState::spinning; }

	// True while a spin sentinel is armed (it is cleared after one read).
	bool memwatch_armed() const { return memwatch_armed_; }

	void reset();

	// Resets the cursors and spins the puller on `spin_command` (RPCS3
	// `set_get`): the guest jumps the puller to a known address and waits.
	void sync_get();

private:
	// Reads one word at the GET cursor without bounds games; false when the
	// word is not there yet.
	bool fetch(u32& out) const;

	static constexpr u32 kDmaWindowMask = kDmaWindowSize - 1;

	std::unique_ptr<u8[]> dma_;
	u32 put_ = 0;        // guest write cursor
	u32 get_ = 0;        // puller read cursor
	u32 command_ = 0;    // command word being decoded
	u32 command_reg_ = 0;// register the next argument belongs to
	u32 command_inc_ = 4;// register stride (0 for a non-increment packet)
	u32 packet_start_reg_ = 0;
	u32 packet_count_ = 0;
	u32 packet_index_ = 0;
	bool packet_increment_ = true;
	u32 remaining_ = 0;  // argument words still owed
	u32 memwatch_addr_ = 0; // spin sentinel: the address being watched
	u32 memwatch_cmp_ = 0;  // spin sentinel: the value being waited on
	// Offset 0 is a legal place to park, so "armed" cannot be encoded as a
	// non-zero address.
	bool memwatch_armed_ = false;
	FifoState state_ = FifoState::running;
};

// Decoders for a command word, exposed for the renderer and for tests.
struct CommandInfo
{
	u32 count = 0;   // argument words in the packet (0 = NOP)
	u32 reg = 0;     // first register offset
	bool increment = true; // false for a non-increment packet
	bool flow_control = false; // jump/call/return: the puller must stop
	bool malformed = false;   // reserved bit pattern with no defined meaning
};

// Classifies a raw command word.
CommandInfo decode_command(u32 command);

// True for the jump/call/return encodings the puller passes through verbatim.
bool is_flow_control(u32 command);

} // namespace cellforge::rsx
