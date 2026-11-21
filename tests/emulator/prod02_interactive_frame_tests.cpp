#include "emulator.h"
#include "devices.h"
#include "system_loop.h"

#include "../input/bridge.h"
#include "../input/input.h"
#include "../kernel/gcm_frame.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace {

class Prod02Controller final : public cellforge::input::HostController
{
public:
	Prod02Controller() : mapping_(cellforge::input::default_dualshock_mapping()) {}

	const std::string& name() const override { return name_; }
	const cellforge::input::ControllerMapping& mapping() const override { return mapping_; }
	bool has_actuators() const override { return false; }
	bool poll(cellforge::input::HostState& out) override
	{
		out = state;
		return true;
	}
	void set_rumble(std::uint8_t, std::uint8_t) override {}

	cellforge::input::HostState state;

private:
	cellforge::input::ControllerMapping mapping_;
	std::string name_ = "prod02 fake controller";
};

struct Prod02Evidence
{
	cellforge::BootResult result;
	cellforge::SystemLoop::Stats stats;
	bool stop_requested = false;
	bool bridge_connected = false;
	std::uint64_t frame_callbacks = 0;
	std::uint64_t first_frame_number = 0;
	std::uint64_t presented_frames_with_pixels = 0;
	std::uint32_t first_presented_width = 0;
	std::uint32_t first_presented_height = 0;
	std::size_t first_presented_bytes = 0;
	std::uint16_t digital2 = 0;
	std::string stats_json;
};

std::vector<std::uint8_t> read_tetris()
{
	const std::string path = std::string(CELLFORGE_GCM_TEST_DATA_DIR) + "/gs_gcm_tetris.elf";
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

Prod02Evidence run_tetris()
{
	Prod02Evidence evidence;
	const std::vector<std::uint8_t> elf = read_tetris();
	if (elf.empty())
	{
		evidence.result.error = "missing gs_gcm_tetris.elf fixture";
		return evidence;
	}

	cellforge::EmulatedDevices devices;
	if (devices.pad().init(1) != cellforge::pad::kErrorNone)
	{
		evidence.result.error = "could not initialize the pad device";
		return evidence;
	}
	cellforge::input::PadBridge bridge(devices.pad(), 0);
	Prod02Controller controller;
	controller.state.buttons[static_cast<std::size_t>(cellforge::input::HostButton::A)] = true;

	cellforge::SystemLoop::Config config;
	config.max_frames = 2;
	config.pace = false;
	cellforge::SystemLoop loop(config);
	cellforge::SystemLoop::Hooks hooks;
	hooks.pump_input = [&] { bridge.poll(controller); };
	hooks.present = [&](const cellforge::FrameView& frame) {
		if (!frame.rgba8.empty() && evidence.presented_frames_with_pixels == 0)
		{
			evidence.first_presented_width = frame.width;
			evidence.first_presented_height = frame.height;
			evidence.first_presented_bytes = frame.rgba8.size();
		}
		if (!frame.rgba8.empty())
		{
			++evidence.presented_frames_with_pixels;
		}
	};
	loop.set_hooks(hooks);

	devices.set_frame_callback([&](const cellforge::kernel::GcmFrame& frame) {
		++evidence.frame_callbacks;
		if (evidence.first_frame_number == 0)
		{
			evidence.first_frame_number = frame.number;
		}

		cellforge::FrameView view;
		view.number = frame.number;
		view.width = frame.image_width != 0 ? frame.image_width : frame.width;
		view.height = frame.image_height != 0 ? frame.image_height : frame.height;
		view.guest_ns = frame.guest_ns;
		if (frame.rgba8 != nullptr && frame.image_width != 0 && frame.image_height != 0)
		{
			const std::size_t bytes = static_cast<std::size_t>(frame.image_width) *
			                          frame.image_height * 4;
			view.rgba8 = std::span<const std::uint8_t>(frame.rgba8, bytes);
		}
		return loop.on_frame(view);
	});

	evidence.result = cellforge::boot_elf(elf.data(), elf.size(), 1ull << 28, &devices);
	(void)devices.pad().read_data(0, 0);
	evidence.stats = loop.stats();
	evidence.stop_requested = loop.stop_requested();
	evidence.bridge_connected = bridge.connected();
	evidence.digital2 = devices.pad().out_data(0)[cellforge::pad::kOffsetDigital2];
	evidence.stats_json = loop.stats_json();
	return evidence;
}

}

TEST(Emulator, Prod02BootsLocalTetrisHomebrew)
{
	const Prod02Evidence evidence = run_tetris();
	ASSERT_TRUE(evidence.result.ok) << evidence.result.error;
	EXPECT_TRUE(evidence.result.loaded);
	EXPECT_FALSE(evidence.result.illegal) << evidence.result.illegal_context;
	EXPECT_TRUE(evidence.result.unresolved_import.empty());
	EXPECT_GT(evidence.result.imports, 0u);
	EXPECT_GE(evidence.result.rsx_draw_calls, 2u);
	EXPECT_GE(evidence.result.rsx_flip_count, 2u);
}

TEST(Emulator, Prod02StopsThroughTwoFrameLoopWithoutStepLimit)
{
	const Prod02Evidence evidence = run_tetris();
	ASSERT_TRUE(evidence.result.ok) << evidence.result.error;
	EXPECT_TRUE(evidence.result.stopped);
	EXPECT_FALSE(evidence.result.step_limit);
	EXPECT_GE(evidence.frame_callbacks, 2u);
	EXPECT_LE(evidence.frame_callbacks, evidence.result.rsx_flip_count);
	EXPECT_GE(evidence.first_frame_number, 1u);
	EXPECT_EQ(evidence.stats.frames, 2u);
	EXPECT_TRUE(evidence.stop_requested);
	EXPECT_EQ(evidence.stats.paced_ns, 0u);
	EXPECT_EQ(evidence.stats.late_frames, 0u);
	EXPECT_NE(evidence.stats_json.find("\"frames\":2"), std::string::npos);
	EXPECT_NE(evidence.stats_json.find("\"stopped\":true"), std::string::npos);
}

TEST(Emulator, Prod02PumpsSyntheticInputIntoGuestPadState)
{
	const Prod02Evidence evidence = run_tetris();
	ASSERT_TRUE(evidence.result.ok) << evidence.result.error;
	EXPECT_EQ(evidence.stats.input_pumps, 2u);
	EXPECT_TRUE(evidence.bridge_connected);
	EXPECT_NE(evidence.digital2 & static_cast<std::uint16_t>(cellforge::pad::Digital2Button::Cross),
	          0u);
}

TEST(Emulator, Prod02PresentsValidCpuReferenceFrame)
{
	const Prod02Evidence evidence = run_tetris();
	ASSERT_TRUE(evidence.result.ok) << evidence.result.error;
	EXPECT_EQ(evidence.stats.presents, 2u);
	EXPECT_GE(evidence.presented_frames_with_pixels, 1u);
	EXPECT_GT(evidence.first_presented_width, 0u);
	EXPECT_GT(evidence.first_presented_height, 0u);
	EXPECT_EQ(evidence.first_presented_bytes,
	          static_cast<std::size_t>(evidence.first_presented_width) *
	              evidence.first_presented_height * 4u);
}

TEST(Emulator, Prod02EvidenceIsDeterministicAcrossRepeatedRuns)
{
	const Prod02Evidence first = run_tetris();
	const Prod02Evidence second = run_tetris();
	ASSERT_TRUE(first.result.ok) << first.result.error;
	ASSERT_TRUE(second.result.ok) << second.result.error;

	EXPECT_EQ(first.result.loaded, second.result.loaded);
	EXPECT_EQ(first.result.stopped, second.result.stopped);
	EXPECT_EQ(first.result.step_limit, second.result.step_limit);
	EXPECT_EQ(first.result.imports, second.result.imports);
	EXPECT_EQ(first.result.rsx_draw_calls, second.result.rsx_draw_calls);
	EXPECT_EQ(first.result.rsx_flip_count, second.result.rsx_flip_count);
	EXPECT_EQ(first.frame_callbacks, second.frame_callbacks);
	EXPECT_EQ(first.stats_json, second.stats_json);
	EXPECT_EQ(first.presented_frames_with_pixels, second.presented_frames_with_pixels);
	EXPECT_EQ(first.first_presented_bytes, second.first_presented_bytes);
	EXPECT_EQ(first.digital2, second.digital2);
}
