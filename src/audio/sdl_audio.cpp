#include "sdl_audio.h"

#include <SDL3/SDL.h>

#include <climits>
#include <cstddef>

// ---------------------------------------------------------------------------
// The one file in the audio chain that touches SDL.
//
// Everything about buffering, pacing, and resampling is in output.cpp so it can
// be tested with a fake device. This adapter only has to be correct about SDL's
// resource rules: init the subsystem, open a stream (which also opens a device),
// resume/pause it, queue bytes, and destroy it on close. SDL_DestroyAudioStream
// closes the device, so there is no separate device handle to release.
// ---------------------------------------------------------------------------

namespace cellforge::audio {

namespace {

constexpr std::size_t kFrameBytes =
    static_cast<std::size_t>(kOutputChannels) * sizeof(f32);

} // namespace

SdlAudioSink::SdlAudioSink() = default;

SdlAudioSink::~SdlAudioSink() {
    close();
}

bool SdlAudioSink::open(u32 sample_rate, u32 frames_per_buffer) {
    if (stream_ != nullptr) {
        return false;
    }

    error_.clear();
    sample_rate_ = sample_rate == 0 ? kDefaultDeviceRate : sample_rate;
    frames_per_buffer_ = frames_per_buffer;

    // Like the input backend, this owns the SDL subsystem for as long as the
    // sink is open. SDL counts init calls, so another subsystem owner is fine.
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        owns_subsystem_ = true;
    } else {
        error_ = SDL_GetError();
        return false;
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = static_cast<int>(kOutputChannels);
    spec.freq = static_cast<int>(sample_rate_);

    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
                                        nullptr, nullptr);
    if (stream_ == nullptr) {
        error_ = SDL_GetError();
        if (owns_subsystem_) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            owns_subsystem_ = false;
        }
        return false;
    }

    return true;
}

bool SdlAudioSink::start() {
    if (stream_ == nullptr) {
        error_ = "audio stream is not open";
        return false;
    }
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        error_ = SDL_GetError();
        return false;
    }
    return true;
}

bool SdlAudioSink::pause() {
    if (stream_ == nullptr) {
        error_ = "audio stream is not open";
        return false;
    }
    if (!SDL_PauseAudioStreamDevice(stream_)) {
        error_ = SDL_GetError();
        return false;
    }
    return true;
}

bool SdlAudioSink::write(const f32* frames, u32 frame_count) {
    if (stream_ == nullptr || frames == nullptr || frame_count == 0) {
        return false;
    }

    const std::size_t bytes = static_cast<std::size_t>(frame_count) * kFrameBytes;
    if (bytes > static_cast<std::size_t>(INT_MAX)) {
        error_ = "audio block is too large for SDL";
        return false;
    }

    if (!SDL_PutAudioStreamData(stream_, frames, static_cast<int>(bytes))) {
        error_ = SDL_GetError();
        return false;
    }
    return true;
}

u32 SdlAudioSink::queued_frames() const {
    if (stream_ == nullptr) {
        return 0;
    }
    const int bytes = SDL_GetAudioStreamQueued(stream_);
    if (bytes <= 0) {
        return 0;
    }
    return static_cast<u32>(bytes / static_cast<int>(kFrameBytes));
}

void SdlAudioSink::close() {
    if (stream_ != nullptr) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    if (owns_subsystem_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        owns_subsystem_ = false;
    }
}

const char* SdlAudioSink::driver_name() const {
    const char* name = SDL_GetCurrentAudioDriver();
    return name != nullptr ? name : "none";
}

} // namespace cellforge::audio
