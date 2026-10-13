#include <gtest/gtest.h>

#include <limits>
#include <vector>

#include "audio.h"

namespace cellforge::audio {
namespace {

// The model is stateless between constructs, so each test builds its own. Two
// guest base addresses are chosen here so the port/index addresses the model
// reports are checkable.
constexpr u64 kBufferBase = 0x01000000ull;
constexpr u64 kIndexBase = 0x02000000ull;

CellAudio make_open() {
    CellAudio audio(kBufferBase, kIndexBase);
    EXPECT_EQ(audio.init(), AudioError::ok);
    return audio;
}

AudioPortParam params(u64 channels, u64 blocks, u64 attr = 0, f32 level = 0.0f) {
    AudioPortParam p;
    p.n_channel = channels;
    p.n_block = blocks;
    p.attr = attr;
    p.level = level;
    return p;
}

// ---------------------------------------------------------------------------
// Lifecycle: cellAudioInit / cellAudioQuit
// ---------------------------------------------------------------------------

TEST(AudioLifecycle, InitRejectsASecondInitAndQuitRejectsADownSystem) {
    CellAudio audio(kBufferBase, kIndexBase);

    EXPECT_EQ(audio.quit(), AudioError::not_init);
    EXPECT_EQ(audio.init(), AudioError::ok);
    EXPECT_TRUE(audio.initialized());
    EXPECT_EQ(audio.init(), AudioError::already_init);
    EXPECT_EQ(audio.quit(), AudioError::ok);
    EXPECT_FALSE(audio.initialized());
    EXPECT_EQ(audio.quit(), AudioError::not_init);
}

TEST(AudioLifecycle, EveryPortEntryPointReportsNotInitFirst) {
    CellAudio audio(kBufferBase, kIndexBase);

    u32 num = 99;
    AudioPortConfig cfg;
    EXPECT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::not_init);
    EXPECT_EQ(audio.port_start(0), AudioError::not_init);
    EXPECT_EQ(audio.port_stop(0), AudioError::not_init);
    EXPECT_EQ(audio.port_close(0), AudioError::not_init);
    EXPECT_EQ(audio.get_port_config(0, cfg), AudioError::not_init);
}

TEST(AudioLifecycle, InitNumbersAndBindsAllEightPorts) {
    CellAudio audio = make_open();

    for (u32 i = 0; i < kPortCount; i++) {
        const AudioPort& p = audio.port(i);
        EXPECT_EQ(p.number, i);
        EXPECT_EQ(p.state, PortState::closed);
        EXPECT_EQ(p.buffer_addr, kBufferBase + static_cast<u64>(kPortOffset) * i);
        EXPECT_EQ(p.index_addr, kIndexBase + static_cast<u64>(kIndexStride) * i);
    }
}

TEST(AudioLifecycle, QuitLeavesPortsUntouchedAndReinitResetsThem) {
    CellAudio audio = make_open();

    u32 num = 0;
    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);

    EXPECT_EQ(audio.quit(), AudioError::ok);
    // Quit does not close ports (cellAudio.cpp:1233).
    EXPECT_EQ(audio.port(num).state, PortState::started);

    EXPECT_EQ(audio.init(), AudioError::ok);
    EXPECT_EQ(audio.port(num).state, PortState::closed);
}

// ---------------------------------------------------------------------------
// Port open: parameter validation and allocation
// ---------------------------------------------------------------------------

TEST(AudioPortOpen, RejectsChannelCountsOtherThanZeroTwoOrEight) {
    CellAudio audio = make_open();
    u32 num = 0;

    for (u64 channels : {1ull, 3ull, 4ull, 6ull, 7ull, 9ull, 16ull}) {
        EXPECT_EQ(audio.port_open(params(channels, 2), num), AudioError::param)
            << "channels=" << channels;
    }
}

TEST(AudioPortOpen, AcceptsZeroChannels) {
    CellAudio audio = make_open();
    u32 num = 0;

    ASSERT_EQ(audio.port_open(params(0, 2), num), AudioError::ok);
    EXPECT_EQ(audio.port(num).num_channels, 0u);
    EXPECT_EQ(audio.port(num).size, 0u); // 0 * 2 * 256 * 4
}

TEST(AudioPortOpen, RejectsBlockCountsOutsideTheReferenceSet) {
    CellAudio audio = make_open();
    u32 num = 0;

    for (u64 blocks : {0ull, 1ull, 3ull, 5ull, 6ull, 7ull, 9ull, 12ull, 31ull, 64ull}) {
        EXPECT_EQ(audio.port_open(params(kPort2Ch, blocks), num), AudioError::param)
            << "blocks=" << blocks;
    }
    for (u64 blocks : {2ull, 4ull, 8ull, 16ull, 32ull}) {
        EXPECT_EQ(audio.port_open(params(kPort2Ch, blocks), num), AudioError::ok)
            << "blocks=" << blocks;
    }
}

TEST(AudioPortOpen, ValidationRunsBeforeAllocation) {
    // A bad request must not consume a slot: eight bad opens leave room for
    // eight good ones.
    CellAudio audio = make_open();
    u32 num = 0;

    for (int i = 0; i < 8; i++) {
        EXPECT_EQ(audio.port_open(params(3, 2), num), AudioError::param);
    }
    for (u32 i = 0; i < kPortCount; i++) {
        EXPECT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
        EXPECT_EQ(num, i);
    }
}

TEST(AudioPortOpen, TakesTheLowestClosedPort) {
    CellAudio audio = make_open();
    u32 num = 0;

    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
    EXPECT_EQ(num, 0u);
    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
    EXPECT_EQ(num, 1u);
    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
    EXPECT_EQ(num, 2u);

    // Freeing port 1 makes it the next one handed out.
    ASSERT_EQ(audio.port_close(1), AudioError::ok);
    ASSERT_EQ(audio.port_open(params(kPort8Ch, 8), num), AudioError::ok);
    EXPECT_EQ(num, 1u);
}

TEST(AudioPortOpen, ReportsPortFullWhenAllEightAreTaken) {
    CellAudio audio = make_open();
    u32 num = 0;

    for (u32 i = 0; i < kPortCount; i++) {
        ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
    }
    EXPECT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::port_full);
}

TEST(AudioPortOpen, LevelDefaultsToOneWithoutTheInitLevelAttribute) {
    CellAudio audio = make_open();
    u32 num = 0;

    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2, /*attr=*/0, /*level=*/0.25f), num),
              AudioError::ok);
    EXPECT_FLOAT_EQ(audio.port(num).level, 1.0f);

    ASSERT_EQ(audio.port_open(params(kPort8Ch, 8, kPortAttrInitLevel, 0.25f), num),
              AudioError::ok);
    EXPECT_FLOAT_EQ(audio.port(num).level, 0.25f);
}

TEST(AudioPortOpen, LevelAtOrBelowMinusOneFailsAndLeavesTheSlotOpened) {
    CellAudio audio = make_open();
    u32 num = 0;

    EXPECT_EQ(audio.port_open(params(kPort2Ch, 2, kPortAttrInitLevel, -1.0f), num),
              AudioError::port_open);
    // The reference checks the level after allocating (cellAudio.cpp:1351), so
    // the slot is consumed even though the call failed.
    EXPECT_EQ(audio.port(0).state, PortState::opened);
    EXPECT_EQ(audio.port(0).num_channels, kPort2Ch);
}

// ---------------------------------------------------------------------------
// State transitions: start / stop / close
// ---------------------------------------------------------------------------

TEST(AudioPortState, StartStopCloseFollowTheReferenceTransitions) {
    CellAudio audio = make_open();
    u32 num = 0;
    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);

    // opened -> started
    EXPECT_EQ(audio.port_start(num), AudioError::ok);
    // started -> started
    EXPECT_EQ(audio.port_start(num), AudioError::port_already_run);
    // started -> opened
    EXPECT_EQ(audio.port_stop(num), AudioError::ok);
    // opened -> stop is not run
    EXPECT_EQ(audio.port_stop(num), AudioError::port_not_run);
    // opened -> closed
    EXPECT_EQ(audio.port_close(num), AudioError::ok);
    // closed -> close again
    EXPECT_EQ(audio.port_close(num), AudioError::port_not_open);
    // closed -> start is not open
    EXPECT_EQ(audio.port_start(num), AudioError::port_not_open);
}

TEST(AudioPortState, StopOnAClosedPortReportsNotRun) {
    CellAudio audio = make_open();
    EXPECT_EQ(audio.port_stop(0), AudioError::port_not_run);
}

TEST(AudioPortState, CloseSucceedsFromStarted) {
    CellAudio audio = make_open();
    u32 num = 0;
    ASSERT_EQ(audio.port_open(params(kPort2Ch, 2), num), AudioError::ok);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);
    EXPECT_EQ(audio.port_close(num), AudioError::ok);
    EXPECT_EQ(audio.port(num).state, PortState::closed);
}

TEST(AudioPortState, PortNumberOutOfRangeReportsParam) {
    CellAudio audio = make_open();
    AudioPortConfig cfg;

    for (u32 bad : {kPortCount, kPortCount + 1, 100u}) {
        EXPECT_EQ(audio.port_start(bad), AudioError::param);
        EXPECT_EQ(audio.port_stop(bad), AudioError::param);
        EXPECT_EQ(audio.port_close(bad), AudioError::param);
        EXPECT_EQ(audio.get_port_config(bad, cfg), AudioError::param);
    }
}

// ---------------------------------------------------------------------------
// get_port_config
// ---------------------------------------------------------------------------

TEST(AudioPortConfig, ReportsStatusForEachState) {
    CellAudio audio = make_open();
    u32 num = 0;
    AudioPortConfig cfg;

    ASSERT_EQ(audio.get_port_config(0, cfg), AudioError::ok);
    EXPECT_EQ(cfg.status, kStatusClose);

    ASSERT_EQ(audio.port_open(params(kPort8Ch, 4), num), AudioError::ok);
    ASSERT_EQ(audio.get_port_config(num, cfg), AudioError::ok);
    EXPECT_EQ(cfg.status, kStatusReady);
    EXPECT_EQ(cfg.n_channel, kPort8Ch);
    EXPECT_EQ(cfg.n_block, 4u);
    EXPECT_EQ(cfg.port_addr, static_cast<u32>(kBufferBase + static_cast<u64>(kPortOffset) * num));

    ASSERT_EQ(audio.port_start(num), AudioError::ok);
    ASSERT_EQ(audio.get_port_config(num, cfg), AudioError::ok);
    EXPECT_EQ(cfg.status, kStatusRun);

    ASSERT_EQ(audio.port_close(num), AudioError::ok);
    ASSERT_EQ(audio.get_port_config(num, cfg), AudioError::ok);
    EXPECT_EQ(cfg.status, kStatusClose);
}

TEST(AudioPortConfig, PortSizeIsChannelsTimesBlocksTimes256SamplesTimes4Bytes) {
    CellAudio audio = make_open();
    u32 num = 0;
    AudioPortConfig cfg;

    ASSERT_EQ(audio.port_open(params(kPort2Ch, 4), num), AudioError::ok);
    ASSERT_EQ(audio.get_port_config(num, cfg), AudioError::ok);
    EXPECT_EQ(cfg.port_size, 2u * 4u * 256u * 4u); // 8192

    ASSERT_EQ(audio.port_close(num), AudioError::ok);
    ASSERT_EQ(audio.port_open(params(kPort8Ch, 32), num), AudioError::ok);
    ASSERT_EQ(audio.get_port_config(num, cfg), AudioError::ok);
    EXPECT_EQ(cfg.port_size, 8u * 32u * 256u * 4u); // 262144 == kPortOffset
    EXPECT_EQ(cfg.port_size, kPortOffset);
}

// ---------------------------------------------------------------------------
// Ringbuffer addressing (audio_port::position / buf_addr)
// ---------------------------------------------------------------------------

TEST(AudioPortRing, PositionNormalisesOffsetModuloBlockCount) {
    CellAudio audio = make_open();
    u32 num = 0;
    ASSERT_EQ(audio.port_open(params(kPort8Ch, 4), num), AudioError::ok);

    audio.set_cursor(num, 2);
    const AudioPort& p = audio.port(num);

    EXPECT_EQ(p.position(0), 2u);
    EXPECT_EQ(p.position(1), 3u);
    // -1 wraps one block behind 2, i.e. block 1.
    EXPECT_EQ(p.position(-1), 1u);
    EXPECT_EQ(p.position(4), 2u); // a full lap
}

TEST(AudioPortRing, BufAddrAdvancesByOneBlockPerPosition) {
    CellAudio audio = make_open();
    u32 num = 0;
    ASSERT_EQ(audio.port_open(params(kPort8Ch, 4), num), AudioError::ok);

    const AudioPort& p = audio.port(num);
    EXPECT_EQ(p.block_size(), 8u * 256u);
    EXPECT_EQ(p.buf_size(), 8u * 256u * 4u); // 8192

    audio.set_cursor(num, 3);
    EXPECT_EQ(p.buf_addr(0), p.buffer_addr + 3ull * p.buf_size());
    EXPECT_EQ(p.buf_addr(1), p.buffer_addr + 0ull * p.buf_size()); // wraps 3 -> 0
}

// ---------------------------------------------------------------------------
// Sample accumulation: cellAudioAdd*Data
// ---------------------------------------------------------------------------

// Opens a port and leaves it open (not started); most accumulation tests only
// need an open slot.
u32 open_port(CellAudio& audio, u64 channels, u64 blocks) {
    u32 num = 0;
    EXPECT_EQ(audio.port_open(params(channels, blocks), num), AudioError::ok);
    return num;
}

TEST(AudioAddData, RequiresTheBlockSampleCountAndATablePort) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    std::vector<f32> src(2 * 256, 1.0f);

    EXPECT_EQ(audio.add_data(num, src.data(), 128, 1.0f), AudioError::param);
    EXPECT_EQ(audio.add_data(num, src.data(), 512, 1.0f), AudioError::param);
    EXPECT_EQ(audio.add_data(kPortCount, src.data(), 256, 1.0f), AudioError::param);
    EXPECT_EQ(audio.add_data(num, src.data(), 256, 1.0f), AudioError::ok);
}

TEST(AudioAddData, RejectsAClosedPort) {
    CellAudio audio = make_open();
    std::vector<f32> src(2 * 256, 1.0f);
    EXPECT_EQ(audio.add_data(0, src.data(), 256, 1.0f), AudioError::port_not_open);
    EXPECT_EQ(audio.add_2ch_data(0, src.data(), 256, 1.0f), AudioError::port_not_open);
    EXPECT_EQ(audio.add_6ch_data(0, src.data(), 1.0f), AudioError::port_not_open);
}

TEST(AudioAddData, AccumulatesEveryChannelScaledByVolume) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    std::vector<f32> src(2 * 256, 1.0f);

    ASSERT_EQ(audio.add_data(num, src.data(), 256, 2.0f), AudioError::ok);
    // A second call accumulates rather than overwriting.
    ASSERT_EQ(audio.add_data(num, src.data(), 256, 2.0f), AudioError::ok);

    const AudioPort& p = audio.port(num);
    EXPECT_FLOAT_EQ(p.samples[0], 4.0f);
    EXPECT_FLOAT_EQ(p.samples[2 * 256 - 1], 4.0f);
}

TEST(AudioAddData, ClampsTheVolumeAndTreatsNonFiniteAsZero) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    std::vector<f32> src(2 * 256, 1.0f);

    ASSERT_EQ(audio.add_data(num, src.data(), 256, 100.0f), AudioError::ok); // clamps to 16
    EXPECT_FLOAT_EQ(audio.port(num).samples[0], kMaxVolume);

    ASSERT_EQ(audio.add_data(num, src.data(), 256, std::numeric_limits<f32>::quiet_NaN()),
              AudioError::ok); // NaN -> 0, no change
    EXPECT_FLOAT_EQ(audio.port(num).samples[0], kMaxVolume);

    ASSERT_EQ(audio.add_data(num, src.data(), 256, -100.0f), AudioError::ok); // clamps to -16
    EXPECT_FLOAT_EQ(audio.port(num).samples[0], 0.0f);
}

TEST(AudioAddData, Add2chWritesBothChannelsOnA2chPort) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    std::vector<f32> src(2 * 256, 0.0f);
    src[0] = 1.0f;  // L
    src[1] = 2.0f;  // R

    ASSERT_EQ(audio.add_2ch_data(num, src.data(), 256, 1.0f), AudioError::ok);
    EXPECT_FLOAT_EQ(audio.port(num).samples[0], 1.0f);
    EXPECT_FLOAT_EQ(audio.port(num).samples[1], 2.0f);
}

TEST(AudioAddData, Add2chWritesOnlyTheFrontPairOnAn8chPort) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    std::vector<f32> src(2 * 256, 0.0f);
    src[0] = 1.0f;
    src[1] = 2.0f;

    ASSERT_EQ(audio.add_2ch_data(num, src.data(), 256, 1.0f), AudioError::ok);
    const AudioPort& p = audio.port(num);
    EXPECT_FLOAT_EQ(p.samples[0], 1.0f); // front L
    EXPECT_FLOAT_EQ(p.samples[1], 2.0f); // front R
    for (u32 ch = 2; ch < 8; ch++) {
        EXPECT_FLOAT_EQ(p.samples[ch], 0.0f) << "channel " << ch;
    }
}

TEST(AudioAddData, Add6chMapsTheReferenceChannelOrder) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    std::vector<f32> src(6 * 256, 0.0f);
    // FL, Center, FR, Surround L, Surround R, LFE -> distinct values.
    src[0] = 10.0f; // FL
    src[1] = 20.0f; // Center
    src[2] = 30.0f; // FR
    src[3] = 40.0f; // Surround L
    src[4] = 50.0f; // Surround R
    src[5] = 60.0f; // LFE

    ASSERT_EQ(audio.add_6ch_data(num, src.data(), 1.0f), AudioError::ok);
    const AudioPort& p = audio.port(num);
    EXPECT_FLOAT_EQ(p.samples[0], 10.0f); // L  <- FL
    EXPECT_FLOAT_EQ(p.samples[1], 30.0f); // R  <- FR
    EXPECT_FLOAT_EQ(p.samples[2], 20.0f); // center
    EXPECT_FLOAT_EQ(p.samples[3], 60.0f); // LFE
    EXPECT_FLOAT_EQ(p.samples[4], 40.0f); // rear L <- surround L
    EXPECT_FLOAT_EQ(p.samples[5], 50.0f); // rear R <- surround R
    EXPECT_FLOAT_EQ(p.samples[6], 0.0f);  // side L untouched
    EXPECT_FLOAT_EQ(p.samples[7], 0.0f);  // side R untouched
}

// ---------------------------------------------------------------------------
// Stereo mixdown: cell_audio_thread::mix (STEREO downmix)
// ---------------------------------------------------------------------------

TEST(AudioMix, IsSilentWhenNoPortHasStarted) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2); // opened, not started
    std::vector<f32> src(2 * 256, 1.0f);
    ASSERT_EQ(audio.add_data(num, src.data(), 256, 1.0f), AudioError::ok);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix_stereo(out), AudioError::ok);
    ASSERT_EQ(out.size(), kStereoFloats);
    for (f32 v : out) {
        EXPECT_FLOAT_EQ(v, 0.0f);
    }
}

TEST(AudioMix, CopiesA2chPortScaledByItsLevel) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    ASSERT_EQ(audio.set_port_level(num, 0.5f), AudioError::ok);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);

    std::vector<f32> src(2 * 256, 1.5f);
    ASSERT_EQ(audio.add_data(num, src.data(), 256, 1.0f), AudioError::ok);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix_stereo(out), AudioError::ok);
    EXPECT_FLOAT_EQ(out[0], 0.75f); // 1.5 * 0.5
    EXPECT_FLOAT_EQ(out[1], 0.75f);
    EXPECT_FLOAT_EQ(out[kStereoFloats - 1], 0.75f);
}

TEST(AudioMix, DownmixesAn8chPortPerTheDolbyStereoRule) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    ASSERT_EQ(audio.port_start(num), AudioError::ok); // level defaults to 1.0

    std::vector<f32> src(6 * 256, 0.0f);
    src[0] = 1.0f; // FL
    src[1] = 2.0f; // Center
    src[2] = 3.0f; // FR
    src[3] = 4.0f; // Surround L
    src[4] = 5.0f; // Surround R
    src[5] = 6.0f; // LFE (not mixed)
    ASSERT_EQ(audio.add_6ch_data(num, src.data(), 1.0f), AudioError::ok);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix_stereo(out), AudioError::ok);

    // left  = FL * -3dB + center / 2 + surround L / 2
    // right = FR * -3dB + center / 2 + surround R / 2
    const f32 left = 1.0f * 0.707f + 2.0f * 0.5f + 4.0f * 0.5f;
    const f32 right = 3.0f * 0.707f + 2.0f * 0.5f + 5.0f * 0.5f;
    EXPECT_NEAR(out[0], left, 1e-4f);
    EXPECT_NEAR(out[1], right, 1e-4f);
    // The second sample had no data.
    EXPECT_NEAR(out[2], 0.0f, 1e-6f);
}

// ---------------------------------------------------------------------------
// cellAudioSetPortLevel
// ---------------------------------------------------------------------------

TEST(AudioSetPortLevel, RequiresAnOpenPortAndAppliesImmediately) {
    CellAudio audio = make_open();
    EXPECT_EQ(audio.set_port_level(0, 0.5f), AudioError::port_not_open);
    EXPECT_EQ(audio.set_port_level(kPortCount, 0.5f), AudioError::param);

    const u32 num = open_port(audio, kPort2Ch, 2);
    EXPECT_EQ(audio.set_port_level(num, 0.25f), AudioError::ok);
    EXPECT_FLOAT_EQ(audio.port(num).level, 0.25f);
}

TEST(AudioSetPortLevel, IgnoresANegativeLevel) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    ASSERT_EQ(audio.set_port_level(num, 0.5f), AudioError::ok);

    EXPECT_EQ(audio.set_port_level(num, -1.0f), AudioError::ok);
    EXPECT_FLOAT_EQ(audio.port(num).level, 0.5f);
}

// ---------------------------------------------------------------------------
// Surround mixdown: the 5.1 / 7.1 branches of cell_audio_thread::mix
// ---------------------------------------------------------------------------

// Fills an 8-channel port so channel `ch` reads back as `ch + 1`.
void fill_8ch(CellAudio& audio, u32 num) {
    std::vector<f32> src(8 * 256, 0.0f);
    for (u32 i = 0; i < 256; i++) {
        for (u32 ch = 0; ch < 8; ch++) {
            src[i * 8 + ch] = static_cast<f32>(ch + 1);
        }
    }
    ASSERT_EQ(audio.add_data(num, src.data(), 256, 1.0f), AudioError::ok);
}

TEST(AudioSurround, MixesADiscrete6chOutputWithThe5_1Downmix) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    ASSERT_EQ(audio.port_start(num), AudioError::ok); // level 1.0
    fill_8ch(audio, num);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix(out, AudioChannelCount::surround_5_1, AudioChannelCount::surround_5_1),
              AudioError::ok);
    ASSERT_EQ(out.size(), 6u * 256u);

    EXPECT_FLOAT_EQ(out[0], 1.0f); // L
    EXPECT_FLOAT_EQ(out[1], 2.0f); // R
    EXPECT_FLOAT_EQ(out[2], 3.0f); // center
    EXPECT_FLOAT_EQ(out[3], 4.0f); // LFE
    // 5.1 folds both the side and rear pair into the rear output.
    EXPECT_FLOAT_EQ(out[4], 5.0f + 7.0f); // side L + rear L
    EXPECT_FLOAT_EQ(out[5], 6.0f + 8.0f); // side R + rear R
}

TEST(AudioSurround, Mixes6chOutputWithThe7_1DownmixKeepingSidesOnly) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);
    fill_8ch(audio, num);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix(out, AudioChannelCount::surround_5_1, AudioChannelCount::surround_7_1),
              AudioError::ok);

    EXPECT_FLOAT_EQ(out[0], 1.0f);
    EXPECT_FLOAT_EQ(out[1], 2.0f);
    EXPECT_FLOAT_EQ(out[2], 3.0f);
    EXPECT_FLOAT_EQ(out[3], 4.0f);
    EXPECT_FLOAT_EQ(out[4], 5.0f); // side L only (rear dropped on a 6ch output)
    EXPECT_FLOAT_EQ(out[5], 6.0f); // side R only
}

TEST(AudioSurround, MixesDiscrete7_1Output) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);
    fill_8ch(audio, num);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix(out, AudioChannelCount::surround_7_1, AudioChannelCount::surround_7_1),
              AudioError::ok);
    ASSERT_EQ(out.size(), 8u * 256u);

    EXPECT_FLOAT_EQ(out[0], 1.0f); // L
    EXPECT_FLOAT_EQ(out[1], 2.0f); // R
    EXPECT_FLOAT_EQ(out[2], 3.0f); // center
    EXPECT_FLOAT_EQ(out[3], 4.0f); // LFE
    EXPECT_FLOAT_EQ(out[4], 7.0f); // rear L
    EXPECT_FLOAT_EQ(out[5], 8.0f); // rear R
    EXPECT_FLOAT_EQ(out[6], 5.0f); // side L
    EXPECT_FLOAT_EQ(out[7], 6.0f); // side R
}

TEST(AudioSurround, FoldTheRearPairInto7_1SidesWithThe5_1Downmix) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort8Ch, 2);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);
    fill_8ch(audio, num);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix(out, AudioChannelCount::surround_7_1, AudioChannelCount::surround_5_1),
              AudioError::ok);

    // On a 7.1 output the front/surround slots 4/5 are the rear pair, so the
    // 5.1 downmix writes the combined side+rear into 6/7 instead.
    EXPECT_FLOAT_EQ(out[4], 0.0f);
    EXPECT_FLOAT_EQ(out[5], 0.0f);
    EXPECT_FLOAT_EQ(out[6], 5.0f + 7.0f);
    EXPECT_FLOAT_EQ(out[7], 6.0f + 8.0f);
}

TEST(AudioSurround, A2chPortOnlyFeedsTheFrontPair) {
    CellAudio audio = make_open();
    const u32 num = open_port(audio, kPort2Ch, 2);
    ASSERT_EQ(audio.port_start(num), AudioError::ok);
    std::vector<f32> src(2 * 256, 0.0f);
    src[0] = 1.0f; // L
    src[1] = 2.0f; // R
    ASSERT_EQ(audio.add_data(num, src.data(), 256, 1.0f), AudioError::ok);

    std::vector<f32> out;
    ASSERT_EQ(audio.mix(out, AudioChannelCount::surround_5_1, AudioChannelCount::surround_5_1),
              AudioError::ok);

    EXPECT_FLOAT_EQ(out[0], 1.0f);
    EXPECT_FLOAT_EQ(out[1], 2.0f);
    for (u32 ch = 2; ch < 6; ch++) {
        EXPECT_FLOAT_EQ(out[ch], 0.0f) << "channel " << ch;
    }
}

} // namespace
} // namespace cellforge::audio
