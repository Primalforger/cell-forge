#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// The `cellAudio*` port state model (RPCS3 `Emu/Cell/Modules/cellAudio.cpp`,
// `Emu/Cell/Modules/cellAudio.h`).
//
// Like the pad model, this is the state machine the entry points drive -- the
// init/quit lifecycle, the eight-port allocation table, the closed / opened /
// started transitions, the parameter validation shared by port opens, and the
// `CellAudioPortConfig` layout. `audio_device` marshals guest calls into it and
// `GuestAudioBridge` supplies the mix cadence and host output; neither is
// required to test the rules here.
//
// What is modelled is exactly the synchronous surface a caller sees: every
// function here returns a `CellAudioError` and mutates only port state. The
// reference's blocking `lv2_sleep` calls around port open/start ("waiting for
// VSH") are not reproduced, because nothing observable depends on them and a
// sleep would make the tests non-deterministic.
//
// The event-queue notification path is modelled as a list of subscribed keys
// plus a sink callback. `audio_device` maps each key to a kernel event queue and
// installs a sink that posts `CELL_AUDIO_EVENT_MIX`; a bare model without a sink
// still tracks subscriptions and periods.
//
// Deliberately absent:
//   - the 13ms volume ramp -- the mix rules themselves are here, the ramp is not.
//
// The sample ring and the accumulation (`cellAudioAdd*Data`) and the mixdown
// (`mix` / `mix_stereo`) *are* modelled, with the port's samples held in host
// memory rather than the guest buffer the port reports. That is what lets the
// arithmetic be tested without a memory space; the guest addresses are still
// tracked (`index_addr`, `buffer_addr`) for a caller that owns the buffer.
//
// One reference behaviour is reproduced even though it looks like a leak: an
// open that fails the level check returns `CELL_AUDIO_ERROR_PORT_OPEN` *after*
// the port has already been marked opened, so the slot stays consumed. That is
// what the reference does; see `port_open`.
// ---------------------------------------------------------------------------

namespace cellforge::audio {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using f32 = float;

// --- Errors (cellAudio.h:16-32) ---------------------------------------------
//
// All sit at 0x8031_07xx, so any return at or above kErrorBase is a failure.

inline constexpr u32 kErrorBase = 0x80310700u;

enum class AudioError : u32 {
    ok = 0,
    already_init = 0x80310701,
    audio_system = 0x80310702,
    not_init = 0x80310703,
    param = 0x80310704,
    port_full = 0x80310705,
    port_already_run = 0x80310706,
    port_not_open = 0x80310707,
    port_not_run = 0x80310708,
    trans_event = 0x80310709,
    port_open = 0x8031070a,
    shared_memory = 0x8031070b,
    mutex = 0x8031070c,
    event_queue = 0x8031070d,
    audio_system_not_found = 0x8031070e,
    tag_not_found = 0x8031070f,
};

inline constexpr u32 error_code(AudioError e) {
    return static_cast<u32>(e);
}

// --- Constants (cellAudio.h:35-125) -----------------------------------------

inline constexpr u32 kPortCount = 8;          // AUDIO_PORT_COUNT
inline constexpr u32 kMaxBlockCount = 32;     // AUDIO_MAX_BLOCK_COUNT
inline constexpr u32 kMaxChannels = 8;        // AUDIO_MAX_CHANNELS_COUNT
inline constexpr u32 kBlockSamples = 256;     // CELL_AUDIO_BLOCK_SAMPLES

inline constexpr u32 kPort2Ch = 2;            // CELL_AUDIO_PORT_2CH
inline constexpr u32 kPort8Ch = 8;            // CELL_AUDIO_PORT_8CH

inline constexpr u64 kBlock8 = 8;             // CELL_AUDIO_BLOCK_8
inline constexpr u64 kBlock16 = 16;           // CELL_AUDIO_BLOCK_16
inline constexpr u64 kBlock32 = 32;           // CELL_AUDIO_BLOCK_32

// Status values reported by `get_port_config`, one per port state.
inline constexpr u32 kStatusClose = 0x1010;   // CELL_AUDIO_STATUS_CLOSE
inline constexpr u32 kStatusReady = 1;        // CELL_AUDIO_STATUS_READY
inline constexpr u32 kStatusRun = 2;          // CELL_AUDIO_STATUS_RUN

inline constexpr u64 kPortAttrInitLevel = 0x0000000000001000ull; // INITLEVEL

// Notify-event flags (`cellAudio.h:42-51`).
inline constexpr u32 kCreateEventFlagSpu = 0x00000001u;
inline constexpr u32 kEventFlagBeforeMix = 0x80000000u;
inline constexpr u32 kEventFlagDecimate2 = 0x08000000u;
inline constexpr u32 kEventFlagDecimate4 = 0x10000000u;
inline constexpr u32 kEventFlagHeadphone = 0x20000000u;
inline constexpr u32 kEventFlagNoMix = 0x40000000u;
inline constexpr u32 kEventMix = 0;

// Source ids stay in the same high range as RPCS3's event-port ids so a guest
// never confuses an audio source with data3 == 0.
inline constexpr u64 kNotifySourceBase = 0x8000000000000000ull;

// One `cellAudioSetNotifyEventQueue` subscription.
struct NotifyQueue {
    u64 key = 0;
    u32 flags = 0;
    u32 queue_id = 0;
    u64 source = 0;
    u64 start_period = 0;
    u64 ack_timestamp = 0;
};

// One port's region in the shared buffer, in bytes:
// 256 samples * 32 blocks * 8 channels * 4 bytes/sample = 0x40000.
inline constexpr u32 kPortOffset =
    kBlockSamples * kMaxBlockCount * kMaxChannels * static_cast<u32>(sizeof(f32));

// `aligned_index_t` is 16 bytes (a u64 index plus 8 bytes of padding).
inline constexpr u32 kIndexStride = 16;

// The shared buffer and index array, matching the module globals the reference
// allocates in `cellAudioInit`.
inline constexpr u32 kAudioBufferSize = kPortCount * kPortOffset;
inline constexpr u32 kAudioIndexSize = kPortCount * kIndexStride;

// One mix period at 48 kHz, rounded to the microsecond clock guest timestamps
// use (256 * 1e6 / 48000 == 5333.33).
inline constexpr u64 kBlockPeriodUs = 5'333;

// A stereo mix block: two channels of 256 samples.
inline constexpr u32 kStereoFloats = 2 * kBlockSamples;

// The mix output layouts and downmix targets (`AudioChannelCnt`). The stereo
// output is 2 floats per sample, 5.1 is 6, 7.1 is 8; the downmix target says how
// an 8-channel port's surround data is folded into the output.
enum class AudioChannelCount : u32 {
    stereo = 2,
    surround_5_1 = 6,
    surround_7_1 = 8,
};

inline constexpr u32 channel_count(AudioChannelCount c) {
    return static_cast<u32>(c);
}

// Volume clamp applied by every `cellAudioAdd*Data` (cellAudio.cpp:1864).
inline constexpr f32 kMinVolume = -16.0f;
inline constexpr f32 kMaxVolume = 16.0f;

// --- Parameter and configuration structs ------------------------------------
//
// Field order and width match the guest structs; there is no byte-swapping in
// the model, so a caller decodes the guest struct first (the same split the RSX
// path uses). `n_channel`, `n_block` and `attr` are u64 because the reference
// types them that way, not because the values need the range.

struct AudioPortParam {
    u64 n_channel = 0;
    u64 n_block = 0;
    u64 attr = 0;
    f32 level = 0.0f;
};

struct AudioPortConfig {
    u64 read_index_addr = 0;
    u32 status = 0;
    u64 n_channel = 0;
    u64 n_block = 0;
    u32 port_size = 0;
    u32 port_addr = 0;
};

enum class PortState : u32 {
    closed = 0,
    opened = 1,
    started = 2,
};

// One of the eight ports (audio_port, cellAudio.h:134-202). The ringbuffer
// helpers are pure functions of `cur_pos`, `num_blocks` and `num_channels`; the
// reference advances `cur_pos` only from the mixing thread, which is not
// modelled, so a caller drives `cur_pos` directly here.
struct AudioPort {
    PortState state = PortState::closed;
    u32 number = 0;

    u32 num_channels = 0;
    u32 num_blocks = 0;
    u64 attr = 0;
    u64 cur_pos = 0;
    u32 size = 0;
    f32 level = 0.0f;

    // Copies of the mixer clock at the last period boundary, as the reference
    // keeps them for cellAudioGetPortBlockTag/GetPortTimestamp.
    u64 global_counter = 0;
    u64 active_counter = 0;
    u64 timestamp_us = 0;

    // Guest addresses, assigned at init from the two base addresses the model
    // is given.
    u64 index_addr = 0; // readIndexAddr
    u64 buffer_addr = 0;

    // The port's sample ring, in host memory. The reference keeps this in the
    // guest buffer the port reports; modelling it locally is what lets the
    // accumulation and mix rules be tested without a memory space. Sized to the
    // port's own buffer on open (`size / sizeof(f32)` floats).
    std::vector<f32> samples;

    // num_channels * 256 samples, the block the ringbuffer is quantised in.
    u32 block_size() const { return num_channels * kBlockSamples; }
    // ...and that block in bytes.
    u32 buf_size() const { return block_size() * static_cast<u32>(sizeof(f32)); }

    // Float offset of the block `offset` blocks from the write cursor.
    u32 block_offset(s32 offset = 0) const { return position(offset) * block_size(); }

    // (audio_port::position) The ring is `num_blocks` long; `offset` is signed
    // and normalised into [0, num_blocks).
    u32 position(s32 offset = 0) const {
        const s32 ofs = (offset % static_cast<s32>(num_blocks)) + static_cast<s32>(num_blocks);
        return (cur_pos + static_cast<u64>(ofs)) % num_blocks;
    }

    // (audio_port::buf_addr) The guest address of the block `offset` from the
    // write cursor.
    u64 buf_addr(s32 offset = 0) const {
        return buffer_addr + static_cast<u64>(position(offset)) * buf_size();
    }
};

// --- The model --------------------------------------------------------------

class CellAudio {
public:
    // Where the shared port buffer and the index array live in guest memory.
    // The reference allocates them as module globals; a caller here supplies the
    // addresses so the port addresses the model reports are the ones the guest
    // will actually use.
    CellAudio(u64 buffer_base = 0, u64 index_base = 0)
        : buffer_base_(buffer_base), index_base_(index_base) {}

    // cellAudioInit. Rejects a second init; otherwise marks the system up and
    // resets all eight ports to closed, numbering them and binding their
    // addresses. Returns ok, not a port number.
    AudioError init();
    // cellAudioQuit. Reports not_init on a down system. Does *not* close ports
    // or touch event queues; only clears the init flag.
    AudioError quit();

    bool initialized() const { return init_; }

    // cellAudioPortOpen. Validates channels ({0,2,8}) and blocks
    // ({2,4,8,16,32}) first, then takes the lowest closed port. Fails PORT_FULL
    // when all eight are taken. The level comes from the param when the INITLEVEL
    // attribute is set and defaults to 1.0; a level <= -1.0 fails PORT_OPEN, and
    // the port is left opened. Unsupported attribute bits are ignored (the
    // reference logs and continues), so they never cause a PARAM.
    AudioError port_open(const AudioPortParam& param, u32& port_num);

    // The three transition entry points. Each reports PARAM for a port number
    // past the table, and the state it actually saw (CAS/exchange result), so
    // "stop an already-stopped port" and "start a running port" are distinct.
    AudioError port_start(u32 port_num);
    AudioError port_stop(u32 port_num);
    AudioError port_close(u32 port_num);

    // cellAudioGetPortConfig. Fills status, channel/block counts and the size and
    // address of the port's buffer region.
    AudioError get_port_config(u32 port_num, AudioPortConfig& config) const;

    const AudioPort& port(u32 port_num) const;

    // Moves a port's write cursor. The reference only advances it from the
    // mixing thread, which is not modelled, so this is how a caller (or a test)
    // positions the ring.
    void set_cursor(u32 port_num, u64 cur_pos);

    // cellAudioSetPortLevel. The reference ramps the level change over ~13ms
    // from the mixing thread; that cadence is not modelled, so the new level
    // takes effect immediately. A negative level is accepted but ignored (the
    // reference logs a todo and leaves the level alone).
    AudioError set_port_level(u32 port_num, f32 level);

    // cellAudioAddData / Add2chData / Add6chData: accumulate `src` into the
    // port's current block, scaled by a clamped volume. `samples` must equal
    // kBlockSamples for the first two; Add6chData always consumes one block.
    // A closed port is rejected rather than indexed (the reference does not
    // check, but a closed port has no block to write into).
    AudioError add_data(u32 port_num, const f32* src, u32 samples, f32 volume);
    AudioError add_2ch_data(u32 port_num, const f32* src, u32 samples, f32 volume);
    AudioError add_6ch_data(u32 port_num, const f32* src, f32 volume);

    // Mixes every started port into an output block of `channels` interleaved
    // channels, `channel_count(channels) * kBlockSamples` floats. The output is
    // overwritten, not accumulated into, and each port's own level scales it.
    // `downmix` selects how an 8-channel port folds into the output: `stereo`
    // (the Dolby rule), `surround_5_1`, or `surround_7_1` (cell_audio_thread::mix).
    AudioError mix(std::vector<f32>& out, AudioChannelCount channels,
                   AudioChannelCount downmix) const;

    // Convenience for the common case: a stereo output with the stereo downmix.
    AudioError mix_stereo(std::vector<f32>& out) const;

    // The mixer side of `mix`: mix the current blocks, then clear them and
    // advance every started port to the next block, recording the period
    // boundary clock for tags and timestamps. This is the operation a host
    // bridge calls once per 256-sample period; the plain `mix` leaves the ring
    // untouched for tests and diagnostics.
    AudioError mix_and_advance(std::vector<f32>& out, AudioChannelCount channels,
                               AudioChannelCount downmix, u64 timestamp_us);
    AudioError mix_stereo_and_advance(std::vector<f32>& out, u64 timestamp_us);

    // cellAudioSetNotifyEventQueue / RemoveNotifyEventQueue. `queue_id` is the
    // LV2 event queue the HLE layer resolved from `key`. Duplicate keys report
    // trans_event, matching the reference; remove also requires the exact flags
    // the subscription was created with.
    AudioError set_notify_event_queue(u64 key, u32 flags, u32 queue_id);
    AudioError remove_notify_event_queue(u64 key, u32 flags);
    void send_ack(u64 data3);

    // Delivery hook installed by the HLE layer. The model calls this once per
    // subscribed queue on each mix period that passes the flag filter.
    using NotifySink = std::function<void(u32 queue_id, u64 source, u64 data1,
                                          u64 data2, u64 data3)>;
    void set_notify_sink(NotifySink sink) { notify_sink_ = std::move(sink); }
    void clear_notify_sink() { notify_sink_ = nullptr; }

    // cellAudioGetPortBlockTag / cellAudioGetPortTimestamp.
    AudioError port_block_tag(u32 port_num, u64 block_no, u64& tag) const;
    AudioError port_timestamp(u32 port_num, u64 tag, u64& stamp) const;

    // Assign the guest shared-buffer addresses before init. The HLE layer
    // allocates one contiguous block and points the ports at it; tests can bind
    // fixed addresses directly.
    AudioError bind_guest_memory(u64 buffer_base, u64 index_base);
    u64 buffer_base() const { return buffer_base_; }
    u64 index_base() const { return index_base_; }
    u64 mix_count() const { return global_counter_; }

    // Publishes the block a port has just been handed after each mix. The HLE
    // layer installs a writer that stores `cur_pos` into the guest read-index
    // array; a bare model (unit tests, a future headless mixer) can leave it
    // unset. The model does not own memory, so this is the only way it can tell
    // the guest which ring slot to fill next.
    using GuestIndexWriter = std::function<void(u32 port_num, u32 index)>;
    void set_guest_index_writer(GuestIndexWriter writer) {
        index_writer_ = std::move(writer);
    }
    void clear_guest_index_writer() { index_writer_ = nullptr; }

private:
    void reset_ports();
    void dispatch_notify_events();

    bool init_ = false;
    u64 buffer_base_ = 0;
    u64 index_base_ = 0;
    u64 global_counter_ = 0;
    u64 last_timestamp_us_ = 0;
    u64 next_notify_source_ = 0;
    GuestIndexWriter index_writer_;
    NotifySink notify_sink_;
    std::vector<NotifyQueue> notify_queues_;
    std::array<AudioPort, kPortCount> ports_{};
};

} // namespace cellforge::audio
