#include "emulator.h"
#include "devices.h"
#include "system_loop.h"

#include "../audio/audio.h"
#include "../audio/guest_audio.h"
#include "../audio/output.h"
#include "../input/bridge.h"
#include "../input/input.h"
#include "../kernel/gcm_frame.h"
#include "../../src/spu/interpreter.h"
#include "../../src/spu/loader.h"
#include "../../src/spu/state.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <span>
#include <string>
#include <vector>

namespace {

struct Prod03GcmSpec
{
	const char* name;
	const char* file;
};

struct Prod03GcmEvidence
{
	std::string name;
	std::string error;
	cellforge::BootResult result;
	cellforge::SystemLoop::Stats stats;
	bool stop_requested = false;
	std::uint64_t frame_callbacks = 0;
	std::uint64_t first_frame_number = 0;
	std::uint64_t zero_width_frames = 0;
	std::uint64_t zero_height_frames = 0;
	std::string performance_json;
};

constexpr Prod03GcmSpec kProd03GcmSamples[]{
	{"gs_gcm_basic_triangle", "gs_gcm_basic_triangle.elf"},
	{"gs_gcm_cube", "gs_gcm_cube.elf"},
	{"gs_gcm_handle_system_cmd", "gs_gcm_handle_system_cmd.elf"},
	{"gs_gcm_hello_world", "gs_gcm_hello_world.elf"},
	{"gs_gcm_tetris", "gs_gcm_tetris.elf"},
};

std::vector<std::uint8_t> read_binary(const std::string& path)
{
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

Prod03GcmEvidence run_gcm_sample(const Prod03GcmSpec& spec)
{
	Prod03GcmEvidence evidence;
	evidence.name = spec.name;
	const std::string path = std::string(CELLFORGE_GCM_TEST_DATA_DIR) + "/" + spec.file;
	const std::vector<std::uint8_t> elf = read_binary(path);
	if (elf.empty())
	{
		evidence.error = "missing fixture " + path;
		return evidence;
	}

	cellforge::EmulatedDevices devices;
	cellforge::SystemLoop::Config config;
	config.max_frames = 2;
	config.pace = false;
	cellforge::SystemLoop loop(config);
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
		if (view.width == 0)
		{
			++evidence.zero_width_frames;
		}
		if (view.height == 0)
		{
			++evidence.zero_height_frames;
		}
		if (frame.rgba8 != nullptr && frame.image_width != 0 && frame.image_height != 0)
		{
			const std::size_t bytes = static_cast<std::size_t>(frame.image_width) *
			                          frame.image_height * 4;
			view.rgba8 = std::span<const std::uint8_t>(frame.rgba8, bytes);
		}
		return loop.on_frame(view);
	});

	evidence.result = cellforge::boot_elf(elf.data(), elf.size(), 1ull << 28, &devices);
	evidence.stats = loop.stats();
	evidence.stop_requested = loop.stop_requested();
	evidence.performance_json = cellforge::to_performance_stats_json(evidence.result.performance);
	return evidence;
}

class Prod03Controller final : public cellforge::input::HostController
{
public:
	Prod03Controller() : mapping_(cellforge::input::default_dualshock_mapping()) {}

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
	std::string name_ = "prod03 fake controller";
};

class Prod03AudioSink final : public cellforge::audio::AudioDeviceSink
{
public:
	bool open(cellforge::audio::u32 sample_rate, cellforge::audio::u32 frames_per_buffer) override
	{
		rate = sample_rate;
		block = frames_per_buffer;
		return true;
	}
	bool start() override { return true; }
	bool pause() override { return true; }
	bool write(const cellforge::audio::f32* frames, cellforge::audio::u32 frame_count) override
	{
		if (frames != nullptr)
		{
			samples.insert(samples.end(), frames,
			               frames + static_cast<std::size_t>(frame_count) *
			                            cellforge::audio::kOutputChannels);
		}
		written_frames += frame_count;
		return true;
	}
	cellforge::audio::u32 queued_frames() const override { return queued; }
	void close() override { queued = 0; }

	cellforge::audio::u32 rate = 0;
	cellforge::audio::u32 block = 0;
	cellforge::audio::u32 queued = 0;
	cellforge::audio::u64 written_frames = 0;
	std::vector<cellforge::audio::f32> samples;
};

struct Prod03TetrisEvidence
{
	cellforge::BootResult result;
	cellforge::SystemLoop::Stats stats;
	bool audio_running = false;
	bool bridge_connected = false;
	bool stop_requested = false;
	std::uint64_t frame_callbacks = 0;
	std::uint64_t presented_frames_with_pixels = 0;
	std::uint32_t first_presented_width = 0;
	std::uint32_t first_presented_height = 0;
	std::size_t first_presented_bytes = 0;
	std::uint16_t digital2 = 0;
	std::uint64_t audio_silent_blocks = 0;
	std::uint64_t audio_guest_blocks = 0;
	std::uint64_t audio_submitted_blocks = 0;
	cellforge::audio::u64 sink_written_frames = 0;
	std::string stats_json;
	std::string audio_stats_json;
};

constexpr std::uint64_t kProd03AudioPeriodNs = 1000000000ull * 256ull /
                                               cellforge::audio::kDefaultDeviceRate;

Prod03TetrisEvidence run_tetris_with_audio()
{
	Prod03TetrisEvidence evidence;
	const std::string path = std::string(CELLFORGE_GCM_TEST_DATA_DIR) + "/gs_gcm_tetris.elf";
	const std::vector<std::uint8_t> elf = read_binary(path);
	if (elf.empty())
	{
		evidence.result.error = "missing " + path;
		return evidence;
	}

	cellforge::EmulatedDevices devices;
	if (devices.pad().init(1) != cellforge::pad::kErrorNone)
	{
		evidence.result.error = "could not initialize the pad device";
		return evidence;
	}

	Prod03AudioSink sink;
	cellforge::audio::HostAudioOutput output(sink, cellforge::audio::kDefaultDeviceRate,
	                                         cellforge::audio::kDefaultBufferFrames, 1u << 20);
	if (!output.open() || !output.start())
	{
		evidence.result.error = "could not start the fake audio output";
		return evidence;
	}
	cellforge::audio::GuestAudioBridge bridge(devices.audio(), output);

	cellforge::input::PadBridge pad_bridge(devices.pad(), 0);
	Prod03Controller controller;
	controller.state.buttons[static_cast<std::size_t>(cellforge::input::HostButton::A)] = true;

	cellforge::SystemLoop::Config config;
	config.max_frames = 2;
	config.pace = false;
	cellforge::SystemLoop loop(config);
	std::uint64_t audio_pump_index = 0;
	cellforge::SystemLoop::Hooks hooks;
	hooks.pump_input = [&] { pad_bridge.poll(controller); };
	hooks.pump_audio = [&] { bridge.pump_at(audio_pump_index++ * kProd03AudioPeriodNs); };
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
	evidence.audio_running = output.running();
	evidence.bridge_connected = pad_bridge.connected();
	evidence.stop_requested = loop.stop_requested();
	evidence.digital2 = devices.pad().out_data(0)[cellforge::pad::kOffsetDigital2];
	evidence.audio_silent_blocks = bridge.silent_blocks();
	evidence.audio_guest_blocks = bridge.guest_blocks();
	evidence.audio_submitted_blocks = bridge.submitted_blocks();
	evidence.sink_written_frames = sink.written_frames;
	evidence.stats_json = loop.stats_json();
	evidence.audio_stats_json = output.stats_json();
	return evidence;
}

struct Prod03SpuEvidence
{
	bool loaded = false;
	bool halted = false;
	bool illegal = false;
	bool step_limit = false;
	std::uint32_t signal = 0;
	std::uint64_t steps = 0;
	std::uint32_t pc = 0;
};

Prod03SpuEvidence run_spu_fixture(const char* name, std::uint64_t max_steps)
{
	Prod03SpuEvidence evidence;
	const std::string path = std::string(CELLFORGE_TEST_DATA_DIR) + "/" + name;
	std::ifstream file(path, std::ios::binary);
	if (!file.good())
	{
		return evidence;
	}
	const std::vector<std::uint8_t> elf{std::istreambuf_iterator<char>(file),
	                                    std::istreambuf_iterator<char>()};
	cellforge::spu::SpuState state;
	const cellforge::spu::SpuLoadResult load =
	    cellforge::spu::spu_load_elf(state, elf.data(), elf.size());
	evidence.loaded = load.ok;
	if (!load.ok)
	{
		return evidence;
	}
	const cellforge::spu::SpuRunResult run = cellforge::spu::spu_run(state, max_steps);
	evidence.halted = run.halted;
	evidence.illegal = run.illegal;
	evidence.step_limit = run.step_limit;
	evidence.signal = run.signal;
	evidence.steps = run.steps;
	evidence.pc = state.pc;
	return evidence;
}

using Prod03Row = std::map<std::string, std::string>;

std::vector<std::string> split_tsv(const std::string& line)
{
	std::vector<std::string> values;
	std::stringstream stream(line);
	std::string value;
	while (std::getline(stream, value, '\t'))
	{
		values.push_back(value);
	}
	return values;
}

std::vector<Prod03Row> load_matrix_rows()
{
	std::ifstream input(std::string(CELLFORGE_MATRIX_TEST_DATA_DIR) + "/compatibility_matrix.tsv");
	std::vector<Prod03Row> rows;
	std::string line;
	if (!std::getline(input, line))
	{
		return rows;
	}
	const std::vector<std::string> header = split_tsv(line);
	while (std::getline(input, line))
	{
		if (line.empty())
		{
			continue;
		}
		const std::vector<std::string> values = split_tsv(line);
		Prod03Row row;
		for (std::size_t i = 0; i < header.size() && i < values.size(); ++i)
		{
			row[header[i]] = values[i];
		}
		rows.push_back(row);
	}
	return rows;
}

std::string matrix_value(const Prod03Row& row, const std::string& key)
{
	const auto it = row.find(key);
	return it == row.end() ? std::string{} : it->second;
}

const Prod03Row* find_matrix_row(const std::vector<Prod03Row>& rows, const std::string& title)
{
	for (const Prod03Row& row : rows)
	{
		if (matrix_value(row, "title") == title)
		{
			return &row;
		}
	}
	return nullptr;
}

}

TEST(Emulator, Prod03MultipleGcmSamplesBootCleanly)
{
	for (const Prod03GcmSpec& spec : kProd03GcmSamples)
	{
		const Prod03GcmEvidence evidence = run_gcm_sample(spec);
		ASSERT_TRUE(evidence.result.ok) << evidence.name << ": " << evidence.error;
		EXPECT_TRUE(evidence.result.loaded) << evidence.name;
		EXPECT_FALSE(evidence.result.illegal) << evidence.name << ": "
		                                     << evidence.result.illegal_context;
		EXPECT_TRUE(evidence.result.unresolved_import.empty()) << evidence.name;
		EXPECT_FALSE(evidence.result.step_limit) << evidence.name;
		EXPECT_TRUE(evidence.result.stopped) << evidence.name;
		EXPECT_GT(evidence.result.imports, 0u) << evidence.name;
		EXPECT_TRUE(evidence.result.device_modules > 0u) << evidence.name;
		EXPECT_EQ(evidence.zero_width_frames, 0u) << evidence.name;
		EXPECT_EQ(evidence.zero_height_frames, 0u) << evidence.name;
		EXPECT_TRUE(evidence.stop_requested) << evidence.name;
	}
}

TEST(Emulator, Prod03GcmSamplesKeepPpuAndRsxEvidence)
{
	for (const Prod03GcmSpec& spec : kProd03GcmSamples)
	{
		const Prod03GcmEvidence evidence = run_gcm_sample(spec);
		ASSERT_TRUE(evidence.result.ok) << evidence.name << ": " << evidence.error;
		EXPECT_EQ(evidence.result.performance.ppu_steps, evidence.result.steps) << evidence.name;
		EXPECT_GT(evidence.result.performance.ppu_steps, 0u) << evidence.name;
		EXPECT_GE(evidence.result.performance.ppu_slices, 1u) << evidence.name;
		EXPECT_EQ(evidence.result.performance.guest_time_ns,
		          evidence.result.performance.workload_latency_ns)
		    << evidence.name;
		EXPECT_EQ(evidence.result.performance.frame_flips, evidence.result.rsx_flip_count)
		    << evidence.name;
		EXPECT_GE(evidence.result.rsx_draw_calls, 2u) << evidence.name;
		EXPECT_GE(evidence.result.rsx_flip_count, 2u) << evidence.name;
		EXPECT_GE(evidence.frame_callbacks, 2u) << evidence.name;
		EXPECT_LE(evidence.frame_callbacks, evidence.result.rsx_flip_count) << evidence.name;
		EXPECT_GE(evidence.first_frame_number, 1u) << evidence.name;
		EXPECT_EQ(evidence.stats.frames, 2u) << evidence.name;
		EXPECT_NE(evidence.performance_json.find("\"throughput\""), std::string::npos)
		    << evidence.name;
		EXPECT_NE(evidence.performance_json.find("\"utilization\""), std::string::npos)
		    << evidence.name;
	}
}

TEST(Emulator, Prod03RealSpuFixturesRunDeterministically)
{
	const Prod03SpuEvidence prog1 = run_spu_fixture("prog1.elf", 64);
	const Prod03SpuEvidence prog1_repeat = run_spu_fixture("prog1.elf", 64);
	ASSERT_TRUE(prog1.loaded);
	ASSERT_TRUE(prog1_repeat.loaded);
	EXPECT_TRUE(prog1.halted);
	EXPECT_FALSE(prog1.illegal);
	EXPECT_FALSE(prog1.step_limit);
	EXPECT_EQ(prog1.signal, 0x210u);
	EXPECT_EQ(prog1.steps, 6u);
	EXPECT_EQ(prog1.signal, prog1_repeat.signal);
	EXPECT_EQ(prog1.steps, prog1_repeat.steps);
	EXPECT_EQ(prog1.pc, prog1_repeat.pc);

	const Prod03SpuEvidence prog2 = run_spu_fixture("prog2.elf", 100000);
	const Prod03SpuEvidence prog2_repeat = run_spu_fixture("prog2.elf", 100000);
	ASSERT_TRUE(prog2.loaded);
	ASSERT_TRUE(prog2_repeat.loaded);
	EXPECT_TRUE(prog2.halted);
	EXPECT_FALSE(prog2.illegal);
	EXPECT_FALSE(prog2.step_limit);
	EXPECT_EQ(prog2.signal, 0u);
	EXPECT_EQ(prog2.steps, 16u);
	EXPECT_EQ(prog2.pc, 0x14u);
	EXPECT_EQ(prog2.signal, prog2_repeat.signal);
	EXPECT_EQ(prog2.steps, prog2_repeat.steps);
	EXPECT_EQ(prog2.pc, prog2_repeat.pc);
}

TEST(Emulator, Prod03TetrisInputAudioFrameAndDeterminismEvidence)
{
	const Prod03TetrisEvidence first = run_tetris_with_audio();
	const Prod03TetrisEvidence second = run_tetris_with_audio();
	ASSERT_TRUE(first.result.ok) << first.result.error;
	ASSERT_TRUE(second.result.ok) << second.result.error;

	EXPECT_TRUE(first.result.loaded);
	EXPECT_FALSE(first.result.illegal) << first.result.illegal_context;
	EXPECT_TRUE(first.result.unresolved_import.empty());
	EXPECT_FALSE(first.result.step_limit);
	EXPECT_TRUE(first.result.stopped);
	EXPECT_TRUE(first.audio_running);
	EXPECT_TRUE(first.bridge_connected);
	EXPECT_TRUE(first.stop_requested);
	EXPECT_EQ(first.stats.frames, 2u);
	EXPECT_EQ(first.stats.input_pumps, 2u);
	EXPECT_EQ(first.stats.audio_pumps, 2u);
	EXPECT_EQ(first.stats.presents, 2u);
	EXPECT_NE(first.digital2 & static_cast<std::uint16_t>(cellforge::pad::Digital2Button::Cross),
	          0u);
	EXPECT_GE(first.presented_frames_with_pixels, 1u);
	EXPECT_GT(first.first_presented_width, 0u);
	EXPECT_GT(first.first_presented_height, 0u);
	EXPECT_EQ(first.first_presented_bytes,
	          static_cast<std::size_t>(first.first_presented_width) *
	              first.first_presented_height * 4u);
	EXPECT_GE(first.audio_silent_blocks, 1u);
	EXPECT_EQ(first.audio_guest_blocks, 0u);
	EXPECT_EQ(first.audio_submitted_blocks, first.audio_silent_blocks);
	EXPECT_GT(first.sink_written_frames, 0u);

	EXPECT_EQ(first.result.steps, second.result.steps);
	EXPECT_EQ(first.result.imports, second.result.imports);
	EXPECT_EQ(first.result.rsx_draw_calls, second.result.rsx_draw_calls);
	EXPECT_EQ(first.result.rsx_flip_count, second.result.rsx_flip_count);
	EXPECT_EQ(first.frame_callbacks, second.frame_callbacks);
	EXPECT_EQ(first.stats_json, second.stats_json);
	EXPECT_EQ(first.audio_silent_blocks, second.audio_silent_blocks);
	EXPECT_EQ(first.audio_guest_blocks, second.audio_guest_blocks);
	EXPECT_EQ(first.audio_submitted_blocks, second.audio_submitted_blocks);
	EXPECT_EQ(first.sink_written_frames, second.sink_written_frames);
	EXPECT_EQ(first.audio_stats_json, second.audio_stats_json);
	EXPECT_EQ(first.digital2, second.digital2);
	EXPECT_EQ(first.presented_frames_with_pixels, second.presented_frames_with_pixels);
	EXPECT_EQ(first.first_presented_bytes, second.first_presented_bytes);
}

TEST(Emulator, Prod03CompatibilityGapsRemainExplicit)
{
	const std::vector<Prod03Row> rows = load_matrix_rows();
	ASSERT_FALSE(rows.empty());
	ASSERT_EQ(rows.size(), 6u);

	const std::array<const char*, 5> samples{
	    "gs_gcm_basic_triangle", "gs_gcm_cube", "gs_gcm_handle_system_cmd",
	    "gs_gcm_hello_world", "gs_gcm_tetris"};
	for (const char* sample : samples)
	{
		const Prod03Row* row = find_matrix_row(rows, sample);
		ASSERT_NE(row, nullptr) << sample;
		EXPECT_EQ(matrix_value(*row, "kind"), "local_homebrew") << sample;
		EXPECT_EQ(matrix_value(*row, "boot"), "YES") << sample;
		EXPECT_EQ(matrix_value(*row, "graphics"), "PARTIAL") << sample;
		EXPECT_EQ(matrix_value(*row, "audio"), "UNKNOWN") << sample;
		EXPECT_EQ(matrix_value(*row, "save"), "UNKNOWN") << sample;
		EXPECT_EQ(matrix_value(*row, "performance"), "UNKNOWN") << sample;
		if (std::string(sample) == "gs_gcm_tetris")
		{
			EXPECT_EQ(matrix_value(*row, "input"), "PARTIAL") << sample;
		}
		else
		{
			EXPECT_EQ(matrix_value(*row, "input"), "UNKNOWN") << sample;
		}
	}
}
