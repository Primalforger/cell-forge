#include "guest_audio.h"

#include "audio.h"
#include "output.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

namespace cellforge::audio {
namespace {

class RecordingSink final : public AudioDeviceSink {
public:
    bool open(u32 sample_rate, u32 frames_per_buffer) override {
        rate = sample_rate;
        block = frames_per_buffer;
        return true;
    }

    bool start() override { return true; }
    bool pause() override { return true; }

    bool write(const f32* frames, u32 frame_count) override {
        written.insert(written.end(), frames,
                       frames + static_cast<std::size_t>(frame_count) * kOutputChannels);
        queued += frame_count;
        return true;
    }

    u32 queued_frames() const override { return queued; }

    void close() override { queued = 0; }

    u32 rate = 0;
    u32 block = 0;
    u32 queued = 0;
    std::vector<f32> written;
};

struct Fixture {
    RecordingSink sink;
    HostAudioOutput output{sink, 48000, kDefaultBufferFrames, 1u << 20};
    CellAudio audio;

    Fixture() { EXPECT_TRUE(output.open()); }
};

TEST(GuestAudioBridge, DoesNothingUntilTheHostOutputRuns) {
    Fixture f;
    GuestAudioBridge bridge(f.audio, f.output);

    EXPECT_EQ(bridge.pump_at(0), 0u);
    EXPECT_TRUE(f.sink.written.empty());
}

TEST(GuestAudioBridge, SubmitsOnePeriodPerElapsedBlockPeriod) {
    Fixture f;
    ASSERT_TRUE(f.output.start());
    GuestAudioBridge bridge(f.audio, f.output);

    EXPECT_EQ(bridge.pump_at(0), 1u);
    const u64 period = bridge.next_period_ns();
    EXPECT_GT(period, 0u);
    EXPECT_EQ(bridge.pump_at(period - 1), 0u);
    EXPECT_EQ(bridge.pump_at(period), 1u);
    EXPECT_EQ(bridge.pump_at(period * 3), 2u);
    EXPECT_EQ(bridge.silent_blocks(), 4u);
    EXPECT_EQ(bridge.guest_blocks(), 0u);
    EXPECT_EQ(f.sink.written.size(), static_cast<std::size_t>(4 * kBlockSamples) *
                                         kOutputChannels);
    for (f32 sample : f.sink.written) {
        EXPECT_FLOAT_EQ(sample, 0.0f);
    }
}

TEST(GuestAudioBridge, CapsABurstAndResynchronisesThePeriodClock) {
    Fixture f;
    ASSERT_TRUE(f.output.start());
    GuestAudioBridge bridge(f.audio, f.output, 48000, 8);

    ASSERT_EQ(bridge.pump_at(0), 1u);
    EXPECT_EQ(bridge.pump_at(1'000'000'000), 8u)
        << "a long host stall must not queue seconds of audio";
    EXPECT_EQ(bridge.next_period_ns(), 1'000'000'000u);
    EXPECT_EQ(bridge.pump_at(1'000'000'000), 1u);
}

TEST(GuestAudioBridge, MixesStartedGuestPortsInsteadOfSilence) {
    Fixture f;
    ASSERT_TRUE(f.output.start());
    ASSERT_EQ(f.audio.bind_guest_memory(0x0100'0000, 0x0120'0000), AudioError::ok);
    ASSERT_EQ(f.audio.init(), AudioError::ok);

    AudioPortParam param;
    param.n_channel = 2;
    param.n_block = 2;
    param.attr = 0;
    param.level = 1.0f;
    u32 port = 0;
    ASSERT_EQ(f.audio.port_open(param, port), AudioError::ok);
    ASSERT_EQ(f.audio.port_start(port), AudioError::ok);

    std::vector<f32> source(static_cast<std::size_t>(kBlockSamples) * 2);
    for (std::size_t i = 0; i < source.size(); i++) {
        source[i] = static_cast<f32>(static_cast<int>(i % 9) - 4) / 8.0f;
    }
    ASSERT_EQ(f.audio.add_data(port, source.data(), kBlockSamples, 1.0f), AudioError::ok);

    GuestAudioBridge bridge(f.audio, f.output);
    ASSERT_EQ(bridge.pump_at(0), 1u);

    EXPECT_EQ(bridge.guest_blocks(), 1u);
    EXPECT_EQ(bridge.silent_blocks(), 0u);
    ASSERT_GE(f.sink.written.size(), source.size());
    EXPECT_FLOAT_EQ(f.sink.written[0], source[0]);
    EXPECT_FLOAT_EQ(f.sink.written[1], source[1]);
    EXPECT_FLOAT_EQ(f.sink.written[511], source[511]);
    EXPECT_EQ(f.audio.mix_count(), 1u);
}

TEST(GuestAudioBridge, ResetRestartsThePeriodClockAndCounters) {
    Fixture f;
    ASSERT_TRUE(f.output.start());
    GuestAudioBridge bridge(f.audio, f.output);

    ASSERT_EQ(bridge.pump_at(100), 1u);
    bridge.reset();
    EXPECT_EQ(bridge.next_period_ns(), 0u);
    EXPECT_EQ(bridge.guest_blocks(), 0u);
    EXPECT_EQ(bridge.silent_blocks(), 0u);

    EXPECT_EQ(bridge.pump_at(50), 1u);
    EXPECT_EQ(bridge.submitted_blocks(), 1u);
}

} // namespace
} // namespace cellforge::audio
