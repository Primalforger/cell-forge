#pragma once

#include <array>
#include <cstdint>
#include <vector>

// ---------------------------------------------------------------------------
// The `cellAudio*` port state model (RPCS3 `Emu/Cell/Modules/cellAudio.cpp`,
// `Emu/Cell/Modules/cellAudio.h`).
//
// Like the pad model, this is only the state machine the entry points drive --
// the init/quit lifecycle, the eight-port allocation table, the closed / opened
// / started transitions, the parameter validation shared by port opens, and the
// `CellAudioPortConfig` layout. It is deliberately *not* wired to a dispatch
// layer or to a host audio backend: the rules are worth having testable on
// their own, and how a guest call arrives (or how samples reach the OS) is a
// separate decision.
//
// What is modelled is exactly the synchronous surface a caller sees: every
// function here returns a `CellAudioError` and mutates only port state. The
// reference's blocking `lv2_sleep` calls around port open/start ("waiting for
// VSH") are not reproduced, because nothing observable depends on them and a
// sleep would make the tests non-deterministic.
//
// Deliberately absent, because each needs a backend or a second subsystem:
//   - the event-queue notification path (`cellAudioSetNotifyEventQueue` and the
//     `CELL_AUDIO_EVENT_MIX` delivery from the audio thread);
//   - the mixing thread's cadence: resampling/time-stretching and the 13ms
//     volume ramp -- the mix rules themselves are here, but the *when* is not.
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

// One port's region in the shared buffer, in bytes:
// 256 samples * 32 blocks * 8 channels * 4 bytes/sample = 0x40000.
inline constexpr u32 kPortOffset =
    kBlockSamples * kMaxBlockCount * kMaxChannels * static_cast<u32>(sizeof(f32));

// `aligned_index_t` is 16 bytes (a u64 index plus 8 bytes of padding).
inline constexpr u32 kIndexStride = 16;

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

private:
    void reset_ports();

    bool init_ = false;
    u64 buffer_base_ = 0;
    u64 index_base_ = 0;
    std::array<AudioPort, kPortCount> ports_{};
};

} // namespace cellforge::audio
