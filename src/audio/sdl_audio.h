#pragma once

#include <string>

#include "output.h"

// Forward-declared so this header stays free of SDL, like the rest of the engine
// headers. Only sdl_audio.cpp includes SDL and knows what the stream is.
struct SDL_AudioStream;

namespace cellforge::audio {

// Host playback through SDL3's default output device.
//
// The stream is opened in SDL's F32/stereo format at the requested rate, which is
// the format the ring already produces. SDL converts to whatever the hardware
// wants. The stream is opened paused and `start` resumes it, matching
// SDL_OpenAudioDeviceStream's contract.
class SdlAudioSink final : public AudioDeviceSink {
public:
    SdlAudioSink();
    ~SdlAudioSink() override;

    SdlAudioSink(const SdlAudioSink&) = delete;
    SdlAudioSink& operator=(const SdlAudioSink&) = delete;

    bool open(u32 sample_rate, u32 frames_per_buffer) override;
    bool start() override;
    bool pause() override;
    bool write(const f32* frames, u32 frame_count) override;
    u32 queued_frames() const override;
    void close() override;

    // Human-readable state for diagnostics. Valid after a failed open as well.
    const std::string& error() const { return error_; }
    u32 sample_rate() const { return sample_rate_; }
    const char* driver_name() const;

private:
    SDL_AudioStream* stream_ = nullptr;
    bool owns_subsystem_ = false;
    u32 sample_rate_ = 0;
    u32 frames_per_buffer_ = 0;
    std::string error_;
};

} // namespace cellforge::audio
