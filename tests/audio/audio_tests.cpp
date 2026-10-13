#include <gtest/gtest.h>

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

} // namespace
} // namespace cellforge::audio
