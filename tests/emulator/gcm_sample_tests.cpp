#include "emulator.h"
#include "devices.h"
#include "system_loop.h"

#include "../kernel/gcm_frame.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

struct GcmSampleSpec
{
	const char* name;
	const char* file;
	std::uint64_t min_draws;
	bool polls_sysutil;
};

class GcmSampleSweep : public ::testing::TestWithParam<GcmSampleSpec> {};

std::vector<std::uint8_t> read_sample(const std::string& path)
{
	std::ifstream f(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_P(GcmSampleSweep, BootsImportsAndFramesUnderSystemLoop)
{
	const GcmSampleSpec spec = GetParam();
	const std::string path = std::string(CELLFORGE_GCM_TEST_DATA_DIR) + "/" + spec.file;
	const std::vector<std::uint8_t> elf = read_sample(path);
	ASSERT_FALSE(elf.empty()) << path;

	cellforge::EmulatedDevices devices;
	cellforge::SystemLoop::Config config;
	config.max_frames = 2;
	config.pace = false;
	cellforge::SystemLoop loop(config);

	std::uint64_t frame_callbacks = 0;
	std::uint64_t first_frame_number = 0;
	devices.set_frame_callback([&](const cellforge::kernel::GcmFrame& frame) {
		++frame_callbacks;
		if (first_frame_number == 0)
			first_frame_number = frame.number;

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
		EXPECT_GT(view.width, 0u);
		EXPECT_GT(view.height, 0u);
		return loop.on_frame(view);
	});

	const cellforge::BootResult r = cellforge::boot_elf(elf.data(), elf.size(), 1ull << 28, &devices);
	ASSERT_TRUE(r.ok) << r.error;
	EXPECT_TRUE(r.loaded);
	EXPECT_FALSE(r.illegal) << r.illegal_context;
	EXPECT_TRUE(r.unresolved_import.empty());
	EXPECT_FALSE(r.step_limit);
	EXPECT_TRUE(r.stopped);
	EXPECT_GT(r.imports, 0u);
	EXPECT_GE(r.rsx_draw_calls, spec.min_draws);
	EXPECT_GE(r.rsx_flip_count, 2u);
	EXPECT_GE(frame_callbacks, 2u);
	EXPECT_LE(frame_callbacks, r.rsx_flip_count);
	EXPECT_GE(first_frame_number, 1u);
	EXPECT_EQ(loop.stats().frames, 2u);
	EXPECT_EQ(loop.stats().presents, 0u);
	EXPECT_TRUE(loop.stop_requested());

	EXPECT_EQ(r.performance.ppu_steps, r.steps);
	EXPECT_GT(r.performance.ppu_steps, 0u);
	EXPECT_GE(r.performance.ppu_slices, 1u);
	EXPECT_EQ(r.performance.guest_time_ns, r.performance.workload_latency_ns);
	EXPECT_EQ(r.performance.frame_flips, r.rsx_flip_count);
	const std::string perf_json = cellforge::to_performance_stats_json(r.performance);
	EXPECT_NE(perf_json.find("\"throughput\""), std::string::npos);
	EXPECT_NE(perf_json.find("\"frame\""), std::string::npos);
	EXPECT_NE(perf_json.find("\"utilization\""), std::string::npos);

	EXPECT_EQ(r.sysutil_registered_callbacks, 1u);
	if (spec.polls_sysutil)
	{
		EXPECT_GE(r.sysutil_callback_read_count, 2u);
		EXPECT_EQ(r.sysutil_pending_callbacks, 0u);
	}
	else
	{
		EXPECT_EQ(r.sysutil_callback_read_count, 0u);
		EXPECT_GE(r.sysutil_pending_callbacks, 1u);
	}
}

INSTANTIATE_TEST_SUITE_P(
	Rpcs3GcmSamples, GcmSampleSweep,
	::testing::Values(GcmSampleSpec{"gs_gcm_basic_triangle", "gs_gcm_basic_triangle.elf", 2, false},
	                  GcmSampleSpec{"gs_gcm_cube", "gs_gcm_cube.elf", 2, true},
	                  GcmSampleSpec{"gs_gcm_handle_system_cmd", "gs_gcm_handle_system_cmd.elf", 2, true},
	                  GcmSampleSpec{"gs_gcm_hello_world", "gs_gcm_hello_world.elf", 2, true},
	                  GcmSampleSpec{"gs_gcm_tetris", "gs_gcm_tetris.elf", 2, false}),
	[](const ::testing::TestParamInfo<GcmSampleSpec>& info) {
		return std::string(info.param.name);
	});
