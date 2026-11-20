#include "output.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <sstream>

namespace cellforge::audio {

AudioStreamBuffer::AudioStreamBuffer(u32 device_rate, u32 capacity_frames)
    : device_rate_(device_rate == 0 ? kDefaultDeviceRate : device_rate),
      source_rate_(device_rate_) {
    capacity_ = std::max<u32>(capacity_frames, 1);
    ring_.assign(static_cast<std::size_t>(capacity_) * kOutputChannels, 0.0f);
}

void AudioStreamBuffer::reset() {
    read_ = 0;
    write_ = 0;
    size_ = 0;
    phase_ = 1.0;
    last_[0] = 0.0f;
    last_[1] = 0.0f;
    has_last_ = false;
    stats_ = {};
}

void AudioStreamBuffer::push(const f32* frames, u32 frame_count, u32 source_rate) {
    if (frames == nullptr || frame_count == 0) {
        return;
    }

    source_rate_ = source_rate == 0 ? device_rate_ : source_rate;
    stats_.pushed_frames += frame_count;

    // Data coordinates for this push are [previous last frame, input frame 0,
    // input frame 1, ...]. That is why the first push starts at 1.0: there is no
    // previous frame, so the first output sample is the first input sample.
    const f32* previous = has_last_ ? last_ : frames;
    const double ratio =
        static_cast<double>(source_rate_) / static_cast<double>(device_rate_);
    if (!std::isfinite(ratio) || ratio <= 0.0) {
        return;
    }

    double position = has_last_ ? phase_ : 1.0;
    bool overflowed = false;
    u32 emitted = 0;

    for (;;) {
        const u32 index = static_cast<u32>(position);
        const double fraction = position - static_cast<double>(index);

        // Need data[index] and data[index + 1]. The final input frame has no
        // successor, so it can only be emitted exactly (fraction == 0); a
        // fractional position past it waits for the next push.
        if (index > frame_count || (index == frame_count && fraction > 0.0)) {
            break;
        }

        const f32* a = index == 0 ? previous
                                  : frames + (index - 1) * kOutputChannels;
        const f32* b = nullptr;
        if (index == 0) {
            b = frames;
        } else if (index == frame_count) {
            b = a;
        } else {
            b = frames + index * kOutputChannels;
        }

        const f32 t = static_cast<f32>(fraction);
        const f32 left = a[0] + (b[0] - a[0]) * t;
        const f32 right = a[1] + (b[1] - a[1]) * t;
        overflowed |= push_frame(left, right);

        ++emitted;
        position += ratio;
    }

    phase_ = position - static_cast<double>(frame_count);
    if (phase_ < 0.0) {
        phase_ = 0.0;
    }
    last_[0] = frames[(frame_count - 1) * kOutputChannels + 0];
    last_[1] = frames[(frame_count - 1) * kOutputChannels + 1];
    has_last_ = true;

    stats_.resampled_frames += emitted;
    if (overflowed) {
        ++stats_.overrun_events;
    }
}

bool AudioStreamBuffer::push_frame(f32 left, f32 right) {
    bool dropped = false;
    if (size_ == capacity_) {
        read_ = (read_ + 1) % capacity_;
        --size_;
        ++stats_.dropped_frames;
        dropped = true;
    }

    ring_[static_cast<std::size_t>(write_) * kOutputChannels + 0] = left;
    ring_[static_cast<std::size_t>(write_) * kOutputChannels + 1] = right;
    write_ = (write_ + 1) % capacity_;
    ++size_;
    return dropped;
}

u32 AudioStreamBuffer::pull(f32* out, u32 frame_count) {
    if (out == nullptr || frame_count == 0) {
        return 0;
    }

    const u32 real = std::min(frame_count, size_);
    for (u32 i = 0; i < real; i++) {
        out[static_cast<std::size_t>(i) * kOutputChannels + 0] =
            ring_[static_cast<std::size_t>(read_) * kOutputChannels + 0];
        out[static_cast<std::size_t>(i) * kOutputChannels + 1] =
            ring_[static_cast<std::size_t>(read_) * kOutputChannels + 1];
        read_ = (read_ + 1) % capacity_;
        --size_;
    }

    if (real < frame_count) {
        std::fill(out + static_cast<std::size_t>(real) * kOutputChannels,
                  out + static_cast<std::size_t>(frame_count) * kOutputChannels,
                  0.0f);
        stats_.underrun_frames += frame_count - real;
        ++stats_.underrun_events;
    }

    stats_.pulled_frames += frame_count;
    return real;
}

std::string AudioStreamBuffer::stats_json() const {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "{\"device_rate\":" << device_rate_
        << ",\"source_rate\":" << source_rate_
        << ",\"capacity_frames\":" << capacity_
        << ",\"available_frames\":" << size_
        << ",\"fill_ratio\":"
        << (capacity_ == 0 ? 0.0 : static_cast<double>(size_) / capacity_)
        << ",\"pushed_frames\":" << stats_.pushed_frames
        << ",\"resampled_frames\":" << stats_.resampled_frames
        << ",\"pulled_frames\":" << stats_.pulled_frames
        << ",\"dropped_frames\":" << stats_.dropped_frames
        << ",\"underrun_frames\":" << stats_.underrun_frames
        << ",\"overrun_events\":" << stats_.overrun_events
        << ",\"underrun_events\":" << stats_.underrun_events << '}';
    return out.str();
}

HostAudioOutput::HostAudioOutput(AudioDeviceSink& sink, u32 device_rate,
                                 u32 capacity_frames, u32 max_queued_frames)
    : sink_(sink),
      buffer_(device_rate, capacity_frames),
      device_rate_(device_rate == 0 ? kDefaultDeviceRate : device_rate),
      max_queued_frames_(std::max<u32>(max_queued_frames, 1)) {}

bool HostAudioOutput::open(u32 frames_per_buffer) {
    if (state_ != AudioOutputState::closed) {
        return false;
    }

    frames_per_buffer_ = frames_per_buffer == 0 ? kBlockSamples : frames_per_buffer;
    if (!sink_.open(device_rate_, frames_per_buffer_)) {
        return false;
    }

    buffer_.reset();
    state_ = AudioOutputState::open;
    return true;
}

bool HostAudioOutput::start() {
    if (state_ != AudioOutputState::open && state_ != AudioOutputState::paused) {
        return false;
    }
    if (!sink_.start()) {
        return false;
    }
    state_ = AudioOutputState::running;
    return true;
}

bool HostAudioOutput::pause() {
    if (state_ != AudioOutputState::running) {
        return false;
    }
    if (!sink_.pause()) {
        return false;
    }
    state_ = AudioOutputState::paused;
    return true;
}

bool HostAudioOutput::submit(const f32* frames, u32 frame_count, u32 source_rate) {
    if (state_ != AudioOutputState::running || frames == nullptr || frame_count == 0) {
        return false;
    }

    buffer_.push(frames, frame_count, source_rate);
    ++submitted_blocks_;
    drain();
    return true;
}

bool HostAudioOutput::pump(AudioMixSource& source, u32 source_rate) {
    if (state_ != AudioOutputState::running || !source) {
        return false;
    }

    std::vector<f32> block;
    if (!source(block) || block.size() != kBlockSamples * kOutputChannels) {
        return false;
    }

    return submit(block.data(), kBlockSamples, source_rate);
}

u32 HostAudioOutput::drain() {
    if (state_ != AudioOutputState::running) {
        return 0;
    }

    ++drain_calls_;

    const u32 queued = sink_.queued_frames();
    const u32 room =
        queued >= max_queued_frames_ ? 0 : max_queued_frames_ - queued;
    if (room == 0) {
        ++pacing_stalls_;
        return 0;
    }

    const u32 frames = std::min(room, buffer_.available());
    if (frames == 0) {
        return 0;
    }

    drain_scratch_.resize(static_cast<std::size_t>(frames) * kOutputChannels);
    buffer_.pull(drain_scratch_.data(), frames);
    if (!sink_.write(drain_scratch_.data(), frames)) {
        ++write_errors_;
        return 0;
    }
    return frames;
}

void HostAudioOutput::shutdown() {
    if (state_ == AudioOutputState::running || state_ == AudioOutputState::paused) {
        sink_.pause();
    }
    if (state_ != AudioOutputState::closed) {
        sink_.close();
    }
    state_ = AudioOutputState::closed;
}

namespace {

const char* state_name(AudioOutputState state) {
    switch (state) {
        case AudioOutputState::closed:
            return "closed";
        case AudioOutputState::open:
            return "open";
        case AudioOutputState::running:
            return "running";
        case AudioOutputState::paused:
            return "paused";
    }
    return "unknown";
}

} // namespace

std::string HostAudioOutput::stats_json() const {
    std::ostringstream out;
    out << "{\"state\":\"" << state_name(state_)
        << "\",\"device_rate\":" << device_rate_
        << ",\"frames_per_buffer\":" << frames_per_buffer_
        << ",\"max_queued_frames\":" << max_queued_frames_
        << ",\"sink_queued_frames\":" << sink_.queued_frames()
        << ",\"submitted_blocks\":" << submitted_blocks_
        << ",\"drain_calls\":" << drain_calls_
        << ",\"write_errors\":" << write_errors_
        << ",\"pacing_stalls\":" << pacing_stalls_
        << ",\"buffer\":" << buffer_.stats_json() << '}';
    return out.str();
}

} // namespace cellforge::audio
