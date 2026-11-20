#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "output.h"

namespace cellforge::audio {
namespace {

std::vector<f32> stereo(std::initializer_list<f32> left,
                        std::initializer_list<f32> right) {
    std::vector<f32> out;
    auto l = left.begin();
    auto r = right.begin();
    for (; l != left.end() && r != right.end(); ++l, ++r) {
        out.push_back(*l);
        out.push_back(*r);
    }
    return out;
}

std::vector<f32> pull_frames(AudioStreamBuffer& buffer, u32 frames) {
    std::vector<f32> out(static_cast<std::size_t>(frames) * kOutputChannels, -1.0f);
    buffer.pull(out.data(), frames);
    return out;
}

class FakeSink final : public AudioDeviceSink {
public:
    bool open(u32 sample_rate, u32 frames_per_buffer) override {
        ++opens;
        rate = sample_rate;
        buffer_frames = frames_per_buffer;
        return allow_open;
    }

    bool start() override {
        ++starts;
        return allow_start;
    }

    bool pause() override {
        ++pauses;
        return allow_pause;
    }

    bool write(const f32* frames, u32 frame_count) override {
        if (!allow_write) {
            return false;
        }
        written.insert(written.end(), frames,
                       frames + static_cast<std::size_t>(frame_count) * kOutputChannels);
        queued += frame_count;
        return true;
    }

    u32 queued_frames() const override { return queued; }

    void close() override {
        ++closes;
        queued = 0;
    }

    void consume(u32 frames) { queued = frames >= queued ? 0 : queued - frames; }

    bool allow_open = true;
    bool allow_start = true;
    bool allow_pause = true;
    bool allow_write = true;
    int opens = 0;
    int starts = 0;
    int pauses = 0;
    int closes = 0;
    u32 queued = 0;
    u32 rate = 0;
    u32 buffer_frames = 0;
    std::vector<f32> written;
};

std::vector<f32> block_of(u32 frames, f32 first) {
    std::vector<f32> out(static_cast<std::size_t>(frames) * kOutputChannels);
    for (u32 i = 0; i < frames; i++) {
        out[static_cast<std::size_t>(i) * 2 + 0] = first + static_cast<f32>(i);
        out[static_cast<std::size_t>(i) * 2 + 1] = first + static_cast<f32>(i) * 10.0f;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Ring and resampler
// ---------------------------------------------------------------------------

TEST(AudioStreamBuffer, PassesFramesThroughWhenRatesMatch) {
    AudioStreamBuffer buffer(48000, 16);
    const std::vector<f32> input = stereo({1.0f, 2.0f, 3.0f}, {10.0f, 20.0f, 30.0f});

    buffer.push(input.data(), 3, 48000);

    EXPECT_EQ(buffer.available(), 3u);
    EXPECT_EQ(pull_frames(buffer, 3), input);
    EXPECT_EQ(buffer.stats().resampled_frames, 3u);
    EXPECT_EQ(buffer.stats().pushed_frames, 3u);
    EXPECT_EQ(buffer.stats().underrun_frames, 0u);
}

TEST(AudioStreamBuffer, UpsamplesWithLinearInterpolationAndCarriesPhase) {
    AudioStreamBuffer buffer(48000, 64);
    const std::vector<f32> first = stereo({0.0f, 1.0f}, {10.0f, 20.0f});
    buffer.push(first.data(), 2, 24000);

    std::vector<f32> out = pull_frames(buffer, 3);
    EXPECT_FLOAT_EQ(out[0], 0.0f);
    EXPECT_FLOAT_EQ(out[1], 10.0f);
    EXPECT_FLOAT_EQ(out[2], 0.5f);
    EXPECT_FLOAT_EQ(out[3], 15.0f);
    EXPECT_FLOAT_EQ(out[4], 1.0f);
    EXPECT_FLOAT_EQ(out[5], 20.0f);

    const std::vector<f32> second = stereo({2.0f, 3.0f}, {30.0f, 40.0f});
    buffer.push(second.data(), 2, 24000);

    out = pull_frames(buffer, 4);
    EXPECT_FLOAT_EQ(out[0], 1.5f);
    EXPECT_FLOAT_EQ(out[1], 25.0f);
    EXPECT_FLOAT_EQ(out[2], 2.0f);
    EXPECT_FLOAT_EQ(out[3], 30.0f);
    EXPECT_FLOAT_EQ(out[4], 2.5f);
    EXPECT_FLOAT_EQ(out[5], 35.0f);
    EXPECT_FLOAT_EQ(out[6], 3.0f);
    EXPECT_FLOAT_EQ(out[7], 40.0f);
}

TEST(AudioStreamBuffer, DownsamplesHalfRateAndKeepsTheCursorAligned) {
    AudioStreamBuffer buffer(48000, 64);
    const std::vector<f32> first = stereo({0.0f, 1.0f, 2.0f, 3.0f},
                                         {0.0f, 10.0f, 20.0f, 30.0f});
    buffer.push(first.data(), 4, 96000);

    std::vector<f32> out = pull_frames(buffer, 2);
    EXPECT_FLOAT_EQ(out[0], 0.0f);
    EXPECT_FLOAT_EQ(out[1], 0.0f);
    EXPECT_FLOAT_EQ(out[2], 2.0f);
    EXPECT_FLOAT_EQ(out[3], 20.0f);

    const std::vector<f32> second = stereo({4.0f, 5.0f, 6.0f, 7.0f},
                                          {40.0f, 50.0f, 60.0f, 70.0f});
    buffer.push(second.data(), 4, 96000);

    out = pull_frames(buffer, 2);
    EXPECT_FLOAT_EQ(out[0], 4.0f);
    EXPECT_FLOAT_EQ(out[1], 40.0f);
    EXPECT_FLOAT_EQ(out[2], 6.0f);
    EXPECT_FLOAT_EQ(out[3], 60.0f);
}

TEST(AudioStreamBuffer, OverflowDropsTheOldestFramesAndCountsThem) {
    AudioStreamBuffer buffer(48000, 4);
    const std::vector<f32> input = stereo({1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f},
                                         {10.0f, 20.0f, 30.0f, 40.0f, 50.0f, 60.0f});
    buffer.push(input.data(), 6, 48000);

    EXPECT_EQ(buffer.available(), 4u);
    EXPECT_EQ(buffer.stats().dropped_frames, 2u);
    EXPECT_EQ(buffer.stats().overrun_events, 1u);

    const std::vector<f32> out = pull_frames(buffer, 4);
    EXPECT_EQ(out, stereo({3.0f, 4.0f, 5.0f, 6.0f}, {30.0f, 40.0f, 50.0f, 60.0f}));
}

TEST(AudioStreamBuffer, StarvationZeroFillsAndCountsAnUnderrun) {
    AudioStreamBuffer buffer(48000, 16);
    const std::vector<f32> input = stereo({1.0f}, {10.0f});
    buffer.push(input.data(), 1, 48000);

    const std::vector<f32> out = pull_frames(buffer, 4);
    EXPECT_EQ(out, stereo({1.0f, 0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f, 0.0f}));
    EXPECT_EQ(buffer.stats().underrun_frames, 3u);
    EXPECT_EQ(buffer.stats().underrun_events, 1u);
}

TEST(AudioStreamBuffer, StatsJsonReportsRatesFillAndCounters) {
    AudioStreamBuffer buffer(44100, 8);
    const std::vector<f32> input = stereo({1.0f, 2.0f}, {10.0f, 20.0f});
    buffer.push(input.data(), 2, 48000);

    const std::string json = buffer.stats_json();
    EXPECT_NE(json.find("\"device_rate\":44100"), std::string::npos);
    EXPECT_NE(json.find("\"source_rate\":48000"), std::string::npos);
    EXPECT_NE(json.find("\"capacity_frames\":8"), std::string::npos);
    EXPECT_NE(json.find("\"pushed_frames\":2"), std::string::npos);
    EXPECT_NE(json.find("\"fill_ratio\":"), std::string::npos);
}

TEST(AudioStreamBuffer, ResetClearsFramesPhaseAndCounters) {
    AudioStreamBuffer buffer(48000, 16);
    const std::vector<f32> input = stereo({1.0f, 2.0f}, {10.0f, 20.0f});
    buffer.push(input.data(), 2, 48000);
    ASSERT_EQ(buffer.available(), 2u);

    buffer.reset();
    EXPECT_EQ(buffer.available(), 0u);
    EXPECT_EQ(buffer.stats().pushed_frames, 0u);

    buffer.push(input.data(), 2, 48000);
    EXPECT_EQ(pull_frames(buffer, 2), input);
}

// ---------------------------------------------------------------------------
// Host lifecycle, pacing, and diagnostics
// ---------------------------------------------------------------------------

TEST(HostAudioOutput, OpensStartsPausesAndShutsDownIdempotently) {
    FakeSink sink;
    HostAudioOutput output(sink, 48000, 16, 8);

    EXPECT_EQ(output.state(), AudioOutputState::closed);
    ASSERT_TRUE(output.open(256));
    EXPECT_EQ(sink.opens, 1);
    EXPECT_EQ(sink.rate, 48000u);
    EXPECT_EQ(sink.buffer_frames, 256u);
    EXPECT_EQ(output.state(), AudioOutputState::open);

    ASSERT_TRUE(output.start());
    EXPECT_EQ(output.state(), AudioOutputState::running);
    ASSERT_TRUE(output.pause());
    EXPECT_EQ(output.state(), AudioOutputState::paused);
    ASSERT_TRUE(output.start());
    EXPECT_EQ(output.state(), AudioOutputState::running);

    output.shutdown();
    EXPECT_EQ(output.state(), AudioOutputState::closed);
    EXPECT_EQ(sink.pauses, 2);
    EXPECT_EQ(sink.closes, 1);

    output.shutdown();
    EXPECT_EQ(sink.closes, 1);
}

TEST(HostAudioOutput, FailedOpenLeavesTheOutputClosed) {
    FakeSink sink;
    sink.allow_open = false;
    HostAudioOutput output(sink, 48000, 16, 8);

    EXPECT_FALSE(output.open());
    EXPECT_EQ(output.state(), AudioOutputState::closed);
    EXPECT_FALSE(output.start());

    output.shutdown();
    EXPECT_EQ(sink.closes, 0);
}

TEST(HostAudioOutput, DrainsOnlyWithinTheQueueCapAndResumesAfterConsumption) {
    FakeSink sink;
    HostAudioOutput output(sink, 48000, 16, 4);
    ASSERT_TRUE(output.open(256));
    ASSERT_TRUE(output.start());

    const std::vector<f32> input = block_of(10, 0.0f);
    ASSERT_TRUE(output.submit(input.data(), 10, 48000));

    EXPECT_EQ(sink.written.size(), 4u * kOutputChannels);
    EXPECT_EQ(output.buffer().available(), 6u);

    EXPECT_EQ(output.drain(), 0u);
    EXPECT_EQ(output.pacing_stalls(), 1u); // the submit drain still had room

    sink.consume(4);
    EXPECT_EQ(output.drain(), 4u);
    sink.consume(4);
    EXPECT_EQ(output.drain(), 2u);
    EXPECT_EQ(output.buffer().available(), 0u);
    EXPECT_EQ(sink.written.size(), 10u * kOutputChannels);
}

TEST(HostAudioOutput, PumpRejectsWrongBlockSizesAndNonRunningStates) {
    FakeSink sink;
    HostAudioOutput output(sink, 48000, 16, 8);

    AudioMixSource short_source = [](std::vector<f32>& out) {
        out.assign(4, 0.0f);
        return true;
    };
    EXPECT_FALSE(output.pump(short_source));

    ASSERT_TRUE(output.open(256));
    AudioMixSource source = [](std::vector<f32>& out) {
        out.assign(kBlockSamples * kOutputChannels, 0.25f);
        return true;
    };
    EXPECT_FALSE(output.pump(source));
    EXPECT_EQ(output.submitted_blocks(), 0u);

    ASSERT_TRUE(output.start());
    ASSERT_TRUE(output.pump(source));
    EXPECT_EQ(output.submitted_blocks(), 1u);
    EXPECT_EQ(output.buffer().stats().pushed_frames, kBlockSamples);
}

TEST(HostAudioOutput, PumpResamplesAGuestBlockToTheDeviceRate) {
    FakeSink sink;
    HostAudioOutput output(sink, 96000, 2048, 1024);
    ASSERT_TRUE(output.open(256));
    ASSERT_TRUE(output.start());

    u32 block = 0;
    AudioMixSource source = [&block](std::vector<f32>& out) {
        out.assign(kBlockSamples * kOutputChannels, 0.0f);
        for (u32 i = 0; i < kBlockSamples; i++) {
            out[static_cast<std::size_t>(i) * 2 + 0] = static_cast<f32>(i + block);
            out[static_cast<std::size_t>(i) * 2 + 1] = 1.0f;
        }
        ++block;
        return true;
    };

    ASSERT_TRUE(output.pump(source, 48000));
    EXPECT_EQ(output.buffer().stats().pushed_frames, kBlockSamples);
    EXPECT_EQ(output.buffer().stats().resampled_frames, 511u);
    EXPECT_GT(sink.written.size(), 0u);
}

TEST(HostAudioOutput, WriteFailureIsCountedAndShutdownStillCloses) {
    FakeSink sink;
    HostAudioOutput output(sink, 48000, 16, 8);
    ASSERT_TRUE(output.open(256));
    ASSERT_TRUE(output.start());

    sink.allow_write = false;
    const std::vector<f32> input = block_of(4, 0.0f);
    ASSERT_TRUE(output.submit(input.data(), 4, 48000));
    EXPECT_EQ(output.write_errors(), 1u);

    output.shutdown();
    EXPECT_EQ(output.state(), AudioOutputState::closed);
    EXPECT_EQ(sink.closes, 1);
}

TEST(HostAudioOutput, PumpsTheCellAudioStereoMix) {
    FakeSink sink;
    HostAudioOutput output(sink, 48000, 1024, 512);
    ASSERT_TRUE(output.open(256));
    ASSERT_TRUE(output.start());

    CellAudio model(0x100000, 0x200000);
    ASSERT_EQ(model.init(), AudioError::ok);
    u32 port = 0;
    ASSERT_EQ(model.port_open(AudioPortParam{2, 2, 0, 1.0f}, port), AudioError::ok);
    ASSERT_EQ(model.port_start(port), AudioError::ok);

    const std::vector<f32> input(kStereoFloats, 0.25f);
    ASSERT_EQ(model.add_2ch_data(port, input.data(), kBlockSamples, 1.0f),
              AudioError::ok);

    AudioMixSource source = [&model](std::vector<f32>& out) {
        return model.mix_stereo(out) == AudioError::ok;
    };
    ASSERT_TRUE(output.pump(source));

    EXPECT_EQ(output.buffer().stats().pushed_frames, kBlockSamples);
    EXPECT_EQ(output.buffer().stats().pulled_frames, kBlockSamples);
    ASSERT_EQ(sink.written.size(), static_cast<std::size_t>(kStereoFloats));
    EXPECT_FLOAT_EQ(sink.written[0], 0.25f);
    EXPECT_FLOAT_EQ(sink.written[1], 0.25f);
}

TEST(HostAudioOutput, StatsJsonIncludesLifecycleAndRingState) {
    FakeSink sink;
    HostAudioOutput output(sink, 44100, 8, 4);
    ASSERT_TRUE(output.open(128));
    ASSERT_TRUE(output.start());

    const std::string json = output.stats_json();
    EXPECT_NE(json.find("\"state\":\"running\""), std::string::npos);
    EXPECT_NE(json.find("\"device_rate\":44100"), std::string::npos);
    EXPECT_NE(json.find("\"frames_per_buffer\":128"), std::string::npos);
    EXPECT_NE(json.find("\"max_queued_frames\":4"), std::string::npos);
    EXPECT_NE(json.find("\"buffer\":{"), std::string::npos);
}

} // namespace
} // namespace cellforge::audio
