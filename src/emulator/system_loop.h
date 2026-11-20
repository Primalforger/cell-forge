#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

namespace cellforge {

// One frame handed to the host frontend. `rgba8` is tightly packed and may be
// empty when the RSX has no CPU-reference image yet; the frame number and guest
// time still describe the flip that produced it.
struct FrameView
{
	std::uint64_t number = 0;
	std::uint32_t width = 0;
	std::uint32_t height = 0;
	std::span<const std::uint8_t> rgba8;
	std::uint64_t guest_ns = 0;
};

// Coordinates the host side of a running guest: input sampling, audio pumping,
// frame presentation, wall-clock pacing, and a single stop/shutdown path.
//
// The loop is deliberately independent of SDL and of the kernel. `on_frame` is
// called from the guest flip callback, where the core has a completed frame;
// every host subsystem is driven from that one place. Tests supply fake hooks,
// while the CLI supplies SDL input/audio and an optional window presenter.
class SystemLoop
{
public:
	struct Config
	{
		std::uint32_t target_fps = 60;
		// 0 means run until the guest exits or a hook requests a stop.
		std::uint64_t max_frames = 0;
		bool pace = true;
	};

	struct Hooks
	{
		std::function<void()> pump_input;
		std::function<void()> pump_audio;
		std::function<void(const FrameView&)> present;
		std::function<void()> shutdown;
		// Injected so pacing is deterministic in tests.
		std::function<std::uint64_t()> now_ns;
		std::function<void(std::uint64_t)> sleep_ns;
	};

	struct Stats
	{
		std::uint64_t frames = 0;
		std::uint64_t input_pumps = 0;
		std::uint64_t audio_pumps = 0;
		std::uint64_t presents = 0;
		std::uint64_t late_frames = 0;
		std::uint64_t paced_ns = 0;
	};

	SystemLoop();
	explicit SystemLoop(Config config, Hooks hooks = {});

	void set_config(Config config) { config_ = config; }
	const Config& config() const { return config_; }
	void set_hooks(Hooks hooks);

	// Returns false when the guest should stop: the frame cap was reached, a
	// hook requested shutdown, or `shutdown()` has run.
	bool on_frame(const FrameView& frame);

	void request_stop() { stop_requested_ = true; }
	bool stop_requested() const { return stop_requested_ || shut_down_; }

	// Runs the shutdown hook once. Idempotent.
	void shutdown();

	const Stats& stats() const { return stats_; }
	std::string stats_json() const;

private:
	void ensure_defaults();
	std::uint64_t target_period_ns() const;

	Config config_{};
	Hooks hooks_{};
	Stats stats_{};
	std::uint64_t next_frame_ns_ = 0;
	bool have_deadline_ = false;
	bool stop_requested_ = false;
	bool shut_down_ = false;
};

} // namespace cellforge
