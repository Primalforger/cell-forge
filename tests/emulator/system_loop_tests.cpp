#include <gtest/gtest.h>

#include "../../src/emulator/system_loop.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

TEST(SystemLoop, DrivesHostSubsystemsOncePerFrame)
{
	SystemLoop loop;
	std::vector<std::string> order;
	std::uint64_t seen_number = 0;
	std::uint64_t seen_guest_ns = 0;
	std::size_t seen_bytes = 0;

	std::uint8_t pixels[4] = {1, 2, 3, 4};
	SystemLoop::Hooks hooks;
	hooks.pump_input = [&] { order.push_back("input"); };
	hooks.pump_audio = [&] { order.push_back("audio"); };
	hooks.present = [&](const FrameView& frame) {
		order.push_back("present");
		seen_number = frame.number;
		seen_guest_ns = frame.guest_ns;
		seen_bytes = frame.rgba8.size();
	};
	hooks.shutdown = [&] { order.push_back("shutdown"); };
	loop.set_hooks(hooks);

	FrameView frame;
	frame.number = 7;
	frame.width = 2;
	frame.height = 2;
	frame.guest_ns = 1234;
	frame.rgba8 = std::span<const std::uint8_t>(pixels, sizeof(pixels));

	ASSERT_TRUE(loop.on_frame(frame));
	ASSERT_EQ(order.size(), 3u);
	EXPECT_EQ(order[0], "input");
	EXPECT_EQ(order[1], "audio");
	EXPECT_EQ(order[2], "present");
	EXPECT_EQ(seen_number, 7u);
	EXPECT_EQ(seen_guest_ns, 1234u);
	EXPECT_EQ(seen_bytes, 4u);
	EXPECT_EQ(loop.stats().frames, 1u);
	EXPECT_EQ(loop.stats().input_pumps, 1u);
	EXPECT_EQ(loop.stats().audio_pumps, 1u);
	EXPECT_EQ(loop.stats().presents, 1u);

	loop.shutdown();
	loop.shutdown();
	ASSERT_EQ(order.size(), 4u);
	EXPECT_EQ(order[3], "shutdown");
	EXPECT_FALSE(loop.on_frame(frame));
}

TEST(SystemLoop, StopsAtFrameCapWithoutPacingPastIt)
{
	SystemLoop::Config config;
	config.max_frames = 2;
	SystemLoop::Hooks hooks;
	std::vector<std::uint64_t> sleeps;
	hooks.now_ns = [] { return std::uint64_t{1'000'000'000}; };
	hooks.sleep_ns = [&](std::uint64_t ns) { sleeps.push_back(ns); };
	SystemLoop loop(config, hooks);

	EXPECT_TRUE(loop.on_frame(FrameView{}));
	EXPECT_FALSE(loop.on_frame(FrameView{}));
	EXPECT_EQ(loop.stats().frames, 2u);
	EXPECT_EQ(loop.stats().presents, 0u);
	EXPECT_TRUE(sleeps.empty());
	EXPECT_TRUE(loop.stop_requested());
}

TEST(SystemLoop, PacesFrameStartsAtTargetRate)
{
	std::uint64_t now = 1'000'000'000;
	std::vector<std::uint64_t> sleeps;

	SystemLoop::Config config;
	config.target_fps = 60;
	SystemLoop::Hooks hooks;
	hooks.now_ns = [&] { return now; };
	hooks.sleep_ns = [&](std::uint64_t ns) {
		sleeps.push_back(ns);
		now += ns;
	};
	SystemLoop loop(config, hooks);

	for (int i = 0; i < 3; ++i)
		EXPECT_TRUE(loop.on_frame(FrameView{}));

	ASSERT_EQ(sleeps.size(), 2u);
	EXPECT_EQ(sleeps[0], 16'666'666u);
	EXPECT_EQ(sleeps[1], 16'666'666u);
	EXPECT_EQ(loop.stats().frames, 3u);
	EXPECT_EQ(loop.stats().paced_ns, 33'333'332u);
	EXPECT_EQ(loop.stats().late_frames, 0u);
}

TEST(SystemLoop, ResyncsAfterLongPause)
{
	std::uint64_t now = 0;
	std::vector<std::uint64_t> sleeps;

	SystemLoop::Config config;
	config.target_fps = 60;
	SystemLoop::Hooks hooks;
	hooks.now_ns = [&] { return now; };
	hooks.sleep_ns = [&](std::uint64_t ns) {
		sleeps.push_back(ns);
		now += ns;
	};
	SystemLoop loop(config, hooks);

	EXPECT_TRUE(loop.on_frame(FrameView{}));
	now = 166'666'660; // ten periods behind the next deadline
	EXPECT_TRUE(loop.on_frame(FrameView{}));
	EXPECT_TRUE(loop.on_frame(FrameView{}));

	EXPECT_EQ(loop.stats().late_frames, 1u);
	ASSERT_EQ(sleeps.size(), 1u);
	EXPECT_EQ(sleeps[0], 16'666'666u);
}

TEST(SystemLoop, PresenterCanRequestStop)
{
	SystemLoop::Config config;
	config.pace = false;
	SystemLoop loop(config);

	std::size_t presents = 0;
	SystemLoop::Hooks hooks;
	hooks.present = [&](const FrameView&) {
		++presents;
		loop.request_stop();
	};
	loop.set_hooks(hooks);

	EXPECT_FALSE(loop.on_frame(FrameView{}));
	EXPECT_EQ(presents, 1u);
	EXPECT_EQ(loop.stats().frames, 1u);
	EXPECT_EQ(loop.stats().presents, 1u);
	EXPECT_TRUE(loop.stop_requested());
}

TEST(SystemLoop, ShutdownIsIdempotentAndStopsFrames)
{
	SystemLoop loop;
	std::size_t shutdowns = 0;
	SystemLoop::Hooks hooks;
	hooks.shutdown = [&] { ++shutdowns; };
	loop.set_hooks(hooks);

	loop.shutdown();
	loop.shutdown();

	EXPECT_EQ(shutdowns, 1u);
	EXPECT_TRUE(loop.stop_requested());
	EXPECT_FALSE(loop.on_frame(FrameView{}));
	EXPECT_NE(loop.stats_json().find("\"stopped\":true"), std::string::npos);
}

TEST(SystemLoop, AcceptsFramesWithoutPixels)
{
	SystemLoop::Config config;
	config.pace = false;
	SystemLoop loop(config);

	bool presented = false;
	SystemLoop::Hooks hooks;
	hooks.present = [&](const FrameView& frame) {
		presented = true;
		EXPECT_TRUE(frame.rgba8.empty());
		EXPECT_EQ(frame.width, 0u);
		EXPECT_EQ(frame.height, 0u);
	};
	loop.set_hooks(hooks);

	EXPECT_TRUE(loop.on_frame(FrameView{}));
	EXPECT_TRUE(presented);
}

} // namespace
