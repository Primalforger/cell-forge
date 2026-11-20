#include "guest_audio.h"

#include <algorithm>
#include <chrono>
#include <cstddef>

namespace cellforge::audio {

GuestAudioBridge::GuestAudioBridge(CellAudio& audio, HostAudioOutput& output, u32 source_rate,
                                   u32 max_blocks_per_pump)
    : audio_(audio),
      output_(output),
      source_rate_(source_rate == 0 ? kDefaultDeviceRate : source_rate),
      max_blocks_per_pump_(max_blocks_per_pump == 0 ? 1 : max_blocks_per_pump),
      block_(static_cast<std::size_t>(kBlockSamples) * kOutputChannels, 0.0f) {}

u64 GuestAudioBridge::block_period_ns() const {
    // 256 * 1e9 / 48000 = 5,333,333 ns. Rounding up keeps the long-run rate at
    // or below the guest's block rate instead of drifting ahead of it.
    constexpr u64 kNsPerSecond = 1'000'000'000ull;
    return (static_cast<u64>(kBlockSamples) * kNsPerSecond + source_rate_ - 1) / source_rate_;
}

u32 GuestAudioBridge::pump() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return pump_at(static_cast<u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()));
}

u32 GuestAudioBridge::pump_at(u64 now_ns) {
    if (!output_.running()) {
        return 0;
    }
    if (!started_) {
        next_ns_ = now_ns;
        started_ = true;
    }

    const u64 period = block_period_ns();
    u32 submitted = 0;
    while (now_ns >= next_ns_ && submitted < max_blocks_per_pump_) {
        const bool guest = audio_.initialized() &&
                           audio_.mix_stereo_and_advance(block_, now_ns / 1000) == AudioError::ok;
        if (!guest) {
            std::fill(block_.begin(), block_.end(), 0.0f);
        }
        if (!output_.submit(block_.data(), kBlockSamples, source_rate_)) {
            break;
        }
        if (guest) {
            ++guest_blocks_;
        } else {
            ++silent_blocks_;
        }
        next_ns_ += period;
        ++submitted;
    }

    // A debugger pause or a slow first shader compile can leave many periods
    // due at once. Submitting all of them would add seconds of latency, so jump
    // the clock forward once the per-call cap is reached.
    if (now_ns >= next_ns_) {
        next_ns_ = now_ns;
    }
    return submitted;
}

void GuestAudioBridge::reset() {
    next_ns_ = 0;
    started_ = false;
    guest_blocks_ = 0;
    silent_blocks_ = 0;
    std::fill(block_.begin(), block_.end(), 0.0f);
}

} // namespace cellforge::audio
