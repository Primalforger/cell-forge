#pragma once

#include "audio.h"
#include "output.h"

#include <cstdint>
#include <vector>

namespace cellforge::audio {

// Drives the cellAudio model at the host device's cadence and feeds the mix to
// `HostAudioOutput`.
//
// A guest port is quantised in 256-sample blocks, while a 60 Hz frame boundary
// is ~3.125 blocks at 48 kHz. Pumping exactly one block per frame would leave
// the device starved; pumping all guest blocks on demand would run the guest's
// clock ahead of the audio. The bridge owns a period clock: each call mixes and
// submits however many periods have elapsed, capped so a suspended process
// cannot queue an unbounded burst. If no guest audio port is initialized it
// submits silence, which keeps an optional host device open independently of
// whether the title ever calls cellAudioInit.
class GuestAudioBridge {
public:
    GuestAudioBridge(CellAudio& audio, HostAudioOutput& output, u32 source_rate = kDefaultDeviceRate,
                     u32 max_blocks_per_pump = 8);

    // Submits every period due at the bridge's steady clock. Returns the number
    // of blocks submitted by this call.
    u32 pump();
    u32 pump_at(u64 now_ns);

    void reset();

    u64 guest_blocks() const { return guest_blocks_; }
    u64 silent_blocks() const { return silent_blocks_; }
    u64 submitted_blocks() const { return guest_blocks_ + silent_blocks_; }
    u32 source_rate() const { return source_rate_; }
    u64 next_period_ns() const { return next_ns_; }

private:
    u64 block_period_ns() const;

    CellAudio& audio_;
    HostAudioOutput& output_;
    u32 source_rate_ = kDefaultDeviceRate;
    u32 max_blocks_per_pump_ = 8;

    u64 next_ns_ = 0;
    bool started_ = false;
    u64 guest_blocks_ = 0;
    u64 silent_blocks_ = 0;
    std::vector<f32> block_;
};

} // namespace cellforge::audio
