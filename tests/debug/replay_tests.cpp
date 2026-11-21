#include "../../src/debug/replay.h"
#include "../../src/emulator/emulator.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using cellforge::debug::ReplayInput;
using cellforge::debug::ReplayMode;
using cellforge::debug::ReplaySession;
using cellforge::debug::ReplaySummary;

std::vector<std::uint8_t> read_sample(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file),
                                     std::istreambuf_iterator<char>());
}

ReplaySession make_session()
{
    ReplaySession session;
    session.id = "roundtrip";
    session.image = "D:/games/test.elf";
    session.image_kind = "self";
    session.image_hash = 0x0123456789abcdefull;
    session.title_id = "TEST00001";
    session.storage_hash = 0xfedcba9876543210ull;
    session.max_steps = 4096;
    session.clock_sec = 17;
    session.clock_nsec = 250;
    session.step_time_ns = 2;
    session.trace_entries = 512;

    ReplayInput input;
    input.source = 3;
    input.tick = 9;
    input.name = "Wireless Controller";
    input.vendor_id = 0x054c;
    input.product_id = 0x0268;
    input.has_accel = true;
    input.has_gyro = true;
    input.has_rumble = true;
    input.buttons = 0xa5;
    input.axes = {-1, 2, -3, 4, 5, 6};
    input.accel_bits = {0x00000001u, 0x80000002u, 0x7f800000u};
    input.gyro_bits = {0x3f800000u, 0xbf800000u, 0x00000000u};
    session.inputs.push_back(input);

    session.expected.steps = 1234;
    session.expected.final_pc = 0x100;
    session.expected.exit_code = -7;
    session.expected.halted = true;
    session.expected.exited = true;
    session.expected.step_limit = false;
    session.expected.stopped = true;
    session.expected.illegal = false;
    session.expected.rsx_flip_count = 8;
    session.expected.trace_digest = 0x1111222233334444ull;
    session.expected.digest = cellforge::debug::replay_summary_digest(session.expected);
    return session;
}

} // namespace

TEST(Replay, SessionTextRoundTripPreservesMetadataInputsAndExpectations)
{
    const ReplaySession source = make_session();
    std::string error;
    ReplaySession parsed;
    ASSERT_TRUE(cellforge::debug::parse_replay_text(
        cellforge::debug::to_replay_text(source), parsed, error))
        << error;

    EXPECT_EQ(parsed.id, source.id);
    EXPECT_EQ(parsed.image, source.image);
    EXPECT_EQ(parsed.image_kind, source.image_kind);
    EXPECT_EQ(parsed.image_hash, source.image_hash);
    EXPECT_EQ(parsed.title_id, source.title_id);
    EXPECT_EQ(parsed.storage_hash, source.storage_hash);
    EXPECT_EQ(parsed.max_steps, source.max_steps);
    EXPECT_EQ(parsed.clock_sec, source.clock_sec);
    EXPECT_EQ(parsed.clock_nsec, source.clock_nsec);
    EXPECT_EQ(parsed.step_time_ns, source.step_time_ns);
    EXPECT_EQ(parsed.trace_entries, source.trace_entries);
    ASSERT_EQ(parsed.inputs.size(), 1u);

    const ReplayInput& input = parsed.inputs.front();
    EXPECT_EQ(input.source, 3u);
    EXPECT_EQ(input.tick, 9u);
    EXPECT_EQ(input.name, "Wireless Controller");
    EXPECT_EQ(input.vendor_id, 0x054c);
    EXPECT_EQ(input.product_id, 0x0268);
    EXPECT_TRUE(input.has_accel);
    EXPECT_TRUE(input.has_gyro);
    EXPECT_TRUE(input.has_rumble);
    EXPECT_EQ(input.buttons, 0xa5u);
    EXPECT_EQ(input.axes, source.inputs.front().axes);
    EXPECT_EQ(input.accel_bits, source.inputs.front().accel_bits);
    EXPECT_EQ(input.gyro_bits, source.inputs.front().gyro_bits);

    EXPECT_EQ(parsed.expected.steps, source.expected.steps);
    EXPECT_EQ(parsed.expected.final_pc, source.expected.final_pc);
    EXPECT_EQ(parsed.expected.exit_code, source.expected.exit_code);
    EXPECT_EQ(parsed.expected.halted, source.expected.halted);
    EXPECT_EQ(parsed.expected.exited, source.expected.exited);
    EXPECT_EQ(parsed.expected.step_limit, source.expected.step_limit);
    EXPECT_EQ(parsed.expected.stopped, source.expected.stopped);
    EXPECT_EQ(parsed.expected.illegal, source.expected.illegal);
    EXPECT_EQ(parsed.expected.rsx_flip_count, source.expected.rsx_flip_count);
    EXPECT_EQ(parsed.expected.trace_digest, source.expected.trace_digest);
    EXPECT_EQ(parsed.expected.digest, source.expected.digest);
    EXPECT_TRUE(cellforge::debug::replay_mismatch(source, parsed).empty());
}

TEST(Replay, MismatchReportIdentifiesChangedStateAndTraceDigest)
{
    ReplaySession expected = make_session();
    ReplaySession actual = expected;
    EXPECT_EQ(cellforge::debug::replay_mismatch(expected, actual), "");

    actual.image_hash ^= 1;
    EXPECT_EQ(cellforge::debug::replay_mismatch(expected, actual), "image hash");
    actual = expected;
    actual.storage_hash ^= 1;
    EXPECT_EQ(cellforge::debug::replay_mismatch(expected, actual), "storage seed hash");
    actual = expected;
    actual.expected.trace_digest ^= 1;
    EXPECT_EQ(cellforge::debug::replay_mismatch(expected, actual),
              "syscall/DMA/scheduler trace digest");
    actual = expected;
    actual.expected.steps += 1;
    EXPECT_EQ(cellforge::debug::replay_mismatch(expected, actual), "retired steps");
}

TEST(Replay, BootRecordsSessionAndDetectsPlaybackMismatch)
{
    const std::string image =
        std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf";
    ASSERT_FALSE(read_sample(image).empty());

    cellforge::DebugOptions options;
    options.replay.mode = ReplayMode::Record;
    options.replay.session.id = "boot";
    options.replay.session.image = image;
    options.replay.session.max_steps = 16;
    options.replay.session.clock_sec = 11;
    options.replay.session.clock_nsec = 22;

    const cellforge::BootResult recorded = cellforge::boot_image(image, 16, nullptr, 0, 0, 0, 0,
                                                                 options);
    ASSERT_TRUE(recorded.ok);
    ASSERT_TRUE(recorded.replay_session_valid);
    EXPECT_EQ(recorded.replay_session.id, "boot");
    EXPECT_EQ(recorded.replay_session.image, image);
    EXPECT_EQ(recorded.replay_session.max_steps, 16u);
    EXPECT_EQ(recorded.replay_session.clock_sec, 11u);
    EXPECT_EQ(recorded.replay_session.clock_nsec, 22u);
    EXPECT_NE(recorded.replay_session.image_hash, 0u);
    EXPECT_NE(recorded.replay_session.expected.trace_digest, 0u);
    EXPECT_EQ(recorded.replay_session.expected.digest,
              cellforge::debug::replay_summary_digest(recorded.replay_session.expected));

    options.replay.mode = ReplayMode::Playback;
    options.replay.session = recorded.replay_session;
    options.replay.session.expected.steps += 1;
    const cellforge::BootResult replayed = cellforge::boot_image(image, 16, nullptr, 0, 0, 0, 0,
                                                                 options);
    ASSERT_TRUE(replayed.ok);
    ASSERT_TRUE(replayed.replay_session_valid);
    EXPECT_EQ(replayed.replay_mismatch, "retired steps");
}

TEST(Replay, BootPlaybackMatchesRecordedSession)
{
    const std::string image =
        std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf";
    ASSERT_FALSE(read_sample(image).empty());

    cellforge::DebugOptions options;
    options.replay.mode = ReplayMode::Record;
    options.replay.session.id = "match";
    options.replay.session.image = image;
    options.replay.session.max_steps = 16;

    const cellforge::BootResult recorded = cellforge::boot_image(image, 16, nullptr, 0, 0, 0, 0,
                                                                 options);
    ASSERT_TRUE(recorded.ok);
    ASSERT_TRUE(recorded.replay_session_valid);

    options.replay.mode = ReplayMode::Playback;
    options.replay.session = recorded.replay_session;
    const cellforge::BootResult replayed = cellforge::boot_image(image, 16, nullptr, 0, 0, 0, 0,
                                                                 options);
    ASSERT_TRUE(replayed.ok);
    ASSERT_TRUE(replayed.replay_session_valid);
    EXPECT_EQ(replayed.replay_session.expected.digest,
              recorded.replay_session.expected.digest);
    EXPECT_EQ(replayed.replay_mismatch, "");
}
