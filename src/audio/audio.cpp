#include "audio.h"

#include <algorithm>
#include <cmath>

namespace cellforge::audio {

namespace {

// The valid channel counts (cellAudio.cpp:1260) and block counts (:1267). The
// channel set includes 0 -- the reference accepts a zero-channel port -- but the
// block set does not include 0.
bool valid_channels(u64 n) {
    return n == kPort2Ch || n == kPort8Ch || n == 0;
}

bool valid_blocks(u64 n) {
    return n == 2 || n == 4 || n == kBlock8 || n == kBlock16 || n == kBlock32;
}

// Volume sanitisation shared by the three Add*Data entry points: a non-finite
// volume becomes 0, otherwise it is clamped to [-16, 16] (cellAudio.cpp:1864).
f32 sanitize_volume(f32 volume) {
    return std::isfinite(volume) ? std::clamp(volume, kMinVolume, kMaxVolume) : 0.0f;
}

const AudioPort& empty_port() {
    static const AudioPort kEmpty{};
    return kEmpty;
}

} // namespace

void CellAudio::reset_ports() {
    for (u32 i = 0; i < kPortCount; i++) {
        AudioPort& p = ports_[i];
        p = AudioPort{};
        p.number = i;
        p.state = PortState::closed;
        p.buffer_addr = buffer_base_ + static_cast<u64>(kPortOffset) * i;
        p.index_addr = index_base_ + static_cast<u64>(kIndexStride) * i;
    }
}

AudioError CellAudio::init() {
    if (init_) {
        return AudioError::already_init;
    }
    reset_ports();
    global_counter_ = 0;
    last_timestamp_us_ = 0;
    init_ = true;
    return AudioError::ok;
}

AudioError CellAudio::quit() {
    if (!init_) {
        return AudioError::not_init;
    }
    // Ports are left as they are; only the init flag drops (cellAudio.cpp:1233).
    index_writer_ = nullptr;
    init_ = false;
    return AudioError::ok;
}

AudioError CellAudio::port_open(const AudioPortParam& param, u32& port_num) {
    if (!init_) {
        return AudioError::not_init;
    }

    if (!valid_channels(param.n_channel) || !valid_blocks(param.n_block)) {
        return AudioError::param;
    }

    // Unsupported attribute bits are only logged upstream (cellAudio.cpp:1276-1308),
    // so they are not a PARAM and are recorded but otherwise ignored.

    // open_port(): lowest closed slot, marked opened (cellAudio.cpp:1031-1042).
    AudioPort* slot = nullptr;
    for (u32 i = 0; i < kPortCount; i++) {
        if (ports_[i].state == PortState::closed) {
            ports_[i].state = PortState::opened;
            slot = &ports_[i];
            break;
        }
    }
    if (slot == nullptr) {
        return AudioError::port_full;
    }

    slot->num_channels = static_cast<u32>(param.n_channel);
    slot->num_blocks = static_cast<u32>(param.n_block);
    slot->attr = param.attr;
    slot->size = slot->num_channels * slot->num_blocks * kBlockSamples *
                 static_cast<u32>(sizeof(f32));
    slot->samples.assign(slot->size / sizeof(f32), 0.0f);
    slot->cur_pos = 0;
    slot->global_counter = global_counter_;
    slot->active_counter = 0;
    slot->timestamp_us = last_timestamp_us_;

    slot->level = (param.attr & kPortAttrInitLevel) ? param.level : 1.0f;

    // The reference checks the level after the port is already opened and does
    // not roll the open back (cellAudio.cpp:1351), so the slot stays consumed.
    if (slot->level <= -1.0f) {
        return AudioError::port_open;
    }

    port_num = slot->number;
    return AudioError::ok;
}

AudioError CellAudio::port_start(u32 port_num) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    const PortState old = p.state;
    if (old == PortState::opened) {
        p.state = PortState::started;
        return AudioError::ok;
    }
    if (old == PortState::closed) {
        return AudioError::port_not_open;
    }
    return AudioError::port_already_run; // started
}

AudioError CellAudio::port_stop(u32 port_num) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    const PortState old = p.state;
    if (old == PortState::started) {
        p.state = PortState::opened;
        return AudioError::ok;
    }
    // Both closed and opened report PORT_NOT_RUN (cellAudio.cpp:1487-1489).
    return AudioError::port_not_run;
}

AudioError CellAudio::port_close(u32 port_num) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    const PortState old = p.state;
    if (old == PortState::closed) {
        return AudioError::port_not_open;
    }
    p.state = PortState::closed;
    return AudioError::ok;
}

AudioError CellAudio::get_port_config(u32 port_num, AudioPortConfig& config) const {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    const AudioPort& p = ports_[port_num];

    config.read_index_addr = p.index_addr;
    switch (p.state) {
    case PortState::closed:
        config.status = kStatusClose;
        break;
    case PortState::opened:
        config.status = kStatusReady;
        break;
    case PortState::started:
        config.status = kStatusRun;
        break;
    default:
        return AudioError::audio_system;
    }

    config.n_channel = p.num_channels;
    config.n_block = p.num_blocks;
    config.port_size = p.size;
    config.port_addr = static_cast<u32>(p.buffer_addr);
    return AudioError::ok;
}

const AudioPort& CellAudio::port(u32 port_num) const {
    return port_num < kPortCount ? ports_[port_num] : empty_port();
}

void CellAudio::set_cursor(u32 port_num, u64 cur_pos) {
    if (port_num < kPortCount) {
        ports_[port_num].cur_pos = cur_pos;
    }
}

AudioError CellAudio::set_port_level(u32 port_num, f32 level) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    if (p.state == PortState::closed) {
        return AudioError::port_not_open;
    }

    // A negative level is accepted but does nothing (cellAudio.cpp:1594-1601).
    if (level >= 0.0f) {
        p.level = level;
    }
    return AudioError::ok;
}

AudioError CellAudio::add_data(u32 port_num, const f32* src, u32 samples, f32 volume) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount || samples != kBlockSamples) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    if (p.state == PortState::closed) {
        return AudioError::port_not_open;
    }

    const f32 v = sanitize_volume(volume);
    const u32 base = p.block_offset(0);
    const u32 count = samples * p.num_channels;
    for (u32 i = 0; i < count; i++) {
        p.samples[base + i] += src[i] * v; // mix all channels
    }
    return AudioError::ok;
}

AudioError CellAudio::add_2ch_data(u32 port_num, const f32* src, u32 samples, f32 volume) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount || samples != kBlockSamples) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    if (p.state == PortState::closed) {
        return AudioError::port_not_open;
    }

    const f32 v = sanitize_volume(volume);
    const u32 base = p.block_offset(0);

    if (p.num_channels == kPort2Ch) {
        for (u32 i = 0; i < samples; i++) {
            p.samples[base + i * 2 + 0] += src[i * 2 + 0] * v; // L
            p.samples[base + i * 2 + 1] += src[i * 2 + 1] * v; // R
        }
    } else if (p.num_channels == kPort8Ch) {
        for (u32 i = 0; i < samples; i++) {
            p.samples[base + i * 8 + 0] += src[i * 2 + 0] * v; // front L
            p.samples[base + i * 8 + 1] += src[i * 2 + 1] * v; // front R
        }
    }
    // A zero-channel port takes nothing; the reference logs and returns ok.
    return AudioError::ok;
}

AudioError CellAudio::add_6ch_data(u32 port_num, const f32* src, f32 volume) {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    AudioPort& p = ports_[port_num];
    if (p.state == PortState::closed) {
        return AudioError::port_not_open;
    }

    const f32 v = sanitize_volume(volume);
    const u32 base = p.block_offset(0);

    if (p.num_channels == kPort8Ch) {
        // src is ordered FL, Center, FR, Surround L, Surround R, LFE
        // (cellAudio.cpp:1960-1966).
        for (u32 i = 0; i < kBlockSamples; i++) {
            p.samples[base + i * 8 + 0] += src[i * 6 + 0] * v; // L
            p.samples[base + i * 8 + 1] += src[i * 6 + 2] * v; // R
            p.samples[base + i * 8 + 2] += src[i * 6 + 1] * v; // center
            p.samples[base + i * 8 + 3] += src[i * 6 + 5] * v; // LFE
            p.samples[base + i * 8 + 4] += src[i * 6 + 3] * v; // rear L
            p.samples[base + i * 8 + 5] += src[i * 6 + 4] * v; // rear R
        }
    }
    return AudioError::ok;
}

AudioError CellAudio::mix(std::vector<f32>& out, AudioChannelCount channels,
                          AudioChannelCount downmix) const {
    const u32 out_channels = channel_count(channels);
    const u32 out_floats = out_channels * kBlockSamples;
    out.assign(out_floats, 0.0f);

    constexpr f32 kMinus3db = 0.707f; // -3 dB, from the Dolby metadata guide

    for (const AudioPort& p : ports_) {
        if (p.state != PortState::started) {
            continue;
        }

        const f32 m = p.level;
        const u32 base = p.block_offset(0);
        const f32* buf = p.samples.data() + base;

        if (p.num_channels == kPort2Ch) {
            for (u32 o = 0, in = 0; o < out_floats; o += out_channels, in += 2) {
                out[o + 0] += buf[in + 0] * m;
                out[o + 1] += buf[in + 1] * m;
            }
        } else if (p.num_channels == kPort8Ch) {
            for (u32 o = 0, in = 0; o < out_floats; o += out_channels, in += 8) {
                const f32 left = buf[in + 0] * m;
                const f32 right = buf[in + 1] * m;
                const f32 center = buf[in + 2] * m;
                const f32 low_freq = buf[in + 3] * m;
                const f32 side_left = buf[in + 4] * m;
                const f32 side_right = buf[in + 5] * m;
                const f32 rear_left = buf[in + 6] * m;
                const f32 rear_right = buf[in + 7] * m;

                if (downmix == AudioChannelCount::stereo) {
                    // The LFE is not mixed in, per the Dolby specification
                    // (cellAudio.cpp:1118).
                    const f32 mid = center * 0.5f;
                    out[o + 0] += left * kMinus3db + mid + side_left * 0.5f + rear_left * 0.5f;
                    out[o + 1] += right * kMinus3db + mid + side_right * 0.5f + rear_right * 0.5f;
                } else if (downmix == AudioChannelCount::surround_5_1) {
                    out[o + 0] += left;
                    out[o + 1] += right;

                    if (out_channels >= 6) { // only if a surround output is configured
                        out[o + 2] += center;
                        out[o + 3] += low_freq;

                        if (out_channels == 6) {
                            out[o + 4] += side_left + rear_left;
                            out[o + 5] += side_right + rear_right;
                        } else {
                            // 7.1: out 4/5 are the rear pair, so the sides go to 6/7.
                            out[o + 6] += side_left + rear_left;
                            out[o + 7] += side_right + rear_right;
                        }
                    }
                } else { // surround_7_1
                    out[o + 0] += left;
                    out[o + 1] += right;

                    if (out_channels >= 6) {
                        out[o + 2] += center;
                        out[o + 3] += low_freq;

                        if (out_channels == 6) {
                            out[o + 4] += side_left;
                            out[o + 5] += side_right;
                        } else {
                            out[o + 4] += rear_left;
                            out[o + 5] += rear_right;
                            out[o + 6] += side_left;
                            out[o + 7] += side_right;
                        }
                    }
                }
            }
        }
    }
    return AudioError::ok;
}

AudioError CellAudio::mix_stereo(std::vector<f32>& out) const {
    return mix(out, AudioChannelCount::stereo, AudioChannelCount::stereo);
}

AudioError CellAudio::mix_and_advance(std::vector<f32>& out, AudioChannelCount channels,
                                      AudioChannelCount downmix, u64 timestamp_us) {
    const AudioError mixed = mix(out, channels, downmix);
    if (mixed != AudioError::ok) {
        return mixed;
    }

    for (AudioPort& p : ports_) {
        if (p.state != PortState::started) {
            continue;
        }

        const u32 base = p.block_offset(0);
        const u32 count = p.block_size();
        if (count != 0) {
            std::fill(p.samples.begin() + base, p.samples.begin() + base + count, 0.0f);
        }

        p.global_counter = global_counter_;
        ++p.active_counter;
        p.timestamp_us = timestamp_us;
        if (p.num_blocks != 0) {
            p.cur_pos = (p.cur_pos + 1) % p.num_blocks;
        }
        if (index_writer_) {
            index_writer_(p.number, static_cast<u32>(p.cur_pos));
        }
    }

    last_timestamp_us_ = timestamp_us;
    ++global_counter_;
    dispatch_notify_events();
    return AudioError::ok;
}

AudioError CellAudio::mix_stereo_and_advance(std::vector<f32>& out, u64 timestamp_us) {
    return mix_and_advance(out, AudioChannelCount::stereo, AudioChannelCount::stereo,
                           timestamp_us);
}

AudioError CellAudio::set_notify_event_queue(u64 key, u32 flags, u32 queue_id) {
    if (!init_) {
        return AudioError::not_init;
    }
    for (const NotifyQueue& q : notify_queues_) {
        if (q.key == key) {
            return AudioError::trans_event;
        }
    }

    NotifyQueue q;
    q.key = key;
    q.flags = flags;
    q.queue_id = queue_id;
    q.source = kNotifySourceBase | (next_notify_source_++ & 0xffff'ffffull);
    q.start_period = global_counter_;
    notify_queues_.push_back(q);
    return AudioError::ok;
}

AudioError CellAudio::remove_notify_event_queue(u64 key, u32 flags) {
    if (!init_) {
        return AudioError::not_init;
    }
    for (auto it = notify_queues_.begin(); it != notify_queues_.end(); ++it) {
        if (it->key != key) {
            continue;
        }
        if (it->flags != flags) {
            return AudioError::trans_event;
        }
        notify_queues_.erase(it);
        return AudioError::ok;
    }
    return AudioError::trans_event;
}

void CellAudio::send_ack(u64 data3) {
    for (NotifyQueue& q : notify_queues_) {
        if (q.source == data3) {
            q.ack_timestamp = global_counter_;
            return;
        }
    }
}

void CellAudio::dispatch_notify_events() {
    if (notify_queues_.empty() || !notify_sink_) {
        return;
    }

    const u64 period = global_counter_;
    const std::vector<NotifyQueue> queues = notify_queues_;
    for (const NotifyQueue& q : queues) {
        if ((q.flags & kEventFlagNoMix) != 0) {
            continue;
        }

        u64 periods = 1;
        if ((q.flags & kEventFlagDecimate2) != 0) {
            periods *= 2;
        }
        if ((q.flags & kEventFlagDecimate4) != 0) {
            periods *= 4;
        }
        if (((period ^ q.start_period) & (periods - 1)) != 0) {
            continue;
        }

        const u64 data3 = (q.flags & kEventFlagBeforeMix) != 0 ? q.source : 0;
        notify_sink_(q.queue_id, q.source, kEventMix, 0, data3);
    }
}

AudioError CellAudio::port_block_tag(u32 port_num, u64 block_no, u64& tag) const {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    const AudioPort& p = ports_[port_num];
    if (p.state == PortState::closed) {
        return AudioError::port_not_open;
    }
    if (block_no >= p.num_blocks) {
        return AudioError::param;
    }

    // Kept in the reference's left-to-right order (cellAudio.cpp:1564), even
    // though asking for a block behind the cursor underflows it.
    tag = p.global_counter + block_no - p.cur_pos;
    return AudioError::ok;
}

AudioError CellAudio::port_timestamp(u32 port_num, u64 tag, u64& stamp) const {
    if (!init_) {
        return AudioError::not_init;
    }
    if (port_num >= kPortCount) {
        return AudioError::param;
    }

    const AudioPort& p = ports_[port_num];
    if (p.state == PortState::closed) {
        return AudioError::port_not_open;
    }
    if (p.global_counter < tag) {
        return AudioError::tag_not_found;
    }

    const u64 delta = p.global_counter - tag;
    stamp = p.timestamp_us - delta * kBlockPeriodUs;
    return AudioError::ok;
}

AudioError CellAudio::bind_guest_memory(u64 buffer_base, u64 index_base) {
    if (init_) {
        return AudioError::already_init;
    }
    if (buffer_base == 0 || index_base == 0) {
        return AudioError::param;
    }

    buffer_base_ = buffer_base;
    index_base_ = index_base;
    return AudioError::ok;
}

} // namespace cellforge::audio
