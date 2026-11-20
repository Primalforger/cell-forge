#include "system_loop.h"

#include <chrono>
#include <sstream>
#include <thread>

namespace cellforge {

namespace {

std::uint64_t steady_now()
{
	return static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now().time_since_epoch())
			.count());
}

void steady_sleep(std::uint64_t ns)
{
	std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

} // namespace

SystemLoop::SystemLoop() : SystemLoop(Config{}, Hooks{}) {}

SystemLoop::SystemLoop(Config config, Hooks hooks) : config_(config), hooks_(std::move(hooks))
{
	ensure_defaults();
}

void SystemLoop::set_hooks(Hooks hooks)
{
	hooks_ = std::move(hooks);
	ensure_defaults();
}

void SystemLoop::ensure_defaults()
{
	if (!hooks_.now_ns)
		hooks_.now_ns = steady_now;
	if (!hooks_.sleep_ns)
		hooks_.sleep_ns = steady_sleep;
}

std::uint64_t SystemLoop::target_period_ns() const
{
	const std::uint32_t fps = config_.target_fps == 0 ? 60 : config_.target_fps;
	const std::uint64_t period = 1'000'000'000ull / fps;
	return period == 0 ? 1 : period;
}

bool SystemLoop::on_frame(const FrameView& frame)
{
	(void)frame;
	if (stop_requested())
		return false;

	// Each completed guest frame is the single tick that drives every host
	// subsystem: sample the pads, keep the audio device fed, then present.
	if (hooks_.pump_input) {
		hooks_.pump_input();
		++stats_.input_pumps;
	}
	if (hooks_.pump_audio) {
		hooks_.pump_audio();
		++stats_.audio_pumps;
	}
	if (hooks_.present) {
		hooks_.present(frame);
		++stats_.presents;
	}

	++stats_.frames;

	if (stop_requested())
		return false;
	if (config_.max_frames != 0 && stats_.frames >= config_.max_frames) {
		request_stop();
		return false;
	}

	if (config_.pace) {
		const std::uint64_t period = target_period_ns();
		const std::uint64_t now = hooks_.now_ns();
		if (!have_deadline_) {
			next_frame_ns_ = now;
			have_deadline_ = true;
		} else if (now < next_frame_ns_) {
			const std::uint64_t wait = next_frame_ns_ - now;
			hooks_.sleep_ns(wait);
			stats_.paced_ns += wait;
		} else if (now > next_frame_ns_ + period) {
			// Too far behind to catch up smoothly; resync instead of
			// spinning through a burst of guest frames.
			++stats_.late_frames;
			next_frame_ns_ = now;
		}
		next_frame_ns_ += period;
	}

	return !stop_requested();
}

void SystemLoop::shutdown()
{
	if (shut_down_)
		return;
	shut_down_ = true;
	stop_requested_ = true;
	if (hooks_.shutdown)
		hooks_.shutdown();
}

std::string SystemLoop::stats_json() const
{
	std::ostringstream out;
	out << "{\"frames\":" << stats_.frames
	    << ",\"input_pumps\":" << stats_.input_pumps
	    << ",\"audio_pumps\":" << stats_.audio_pumps
	    << ",\"presents\":" << stats_.presents
	    << ",\"late_frames\":" << stats_.late_frames
	    << ",\"paced_ms\":" << (stats_.paced_ns / 1'000'000ull)
	    << ",\"stopped\":" << (stop_requested() ? "true" : "false") << "}";
	return out.str();
}

} // namespace cellforge
