#include "audio.h"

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
    init_ = true;
    return AudioError::ok;
}

AudioError CellAudio::quit() {
    if (!init_) {
        return AudioError::not_init;
    }
    // Ports are left as they are; only the init flag drops (cellAudio.cpp:1233).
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
    slot->cur_pos = 0;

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

} // namespace cellforge::audio
