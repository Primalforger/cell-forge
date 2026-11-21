#pragma once

#include <cstdint>
#include <sstream>
#include <string>

namespace cellforge {

struct PerformanceStats
{
	std::uint64_t ppu_steps = 0;
	std::uint64_t spu_steps = 0;
	std::uint64_t callback_steps = 0;
	std::uint64_t guest_time_ns = 0;
	std::uint64_t workload_latency_ns = 0;
	std::uint64_t spu_dma_get_bytes = 0;
	std::uint64_t spu_dma_put_bytes = 0;
	std::uint64_t spu_dma_zero_bytes = 0;
	std::uint64_t spu_dma_transfers = 0;
	std::uint64_t spu_dma_faults = 0;
	std::uint64_t memory_proxy_bytes = 0;
	std::uint64_t sync_blocks = 0;
	std::uint64_t sync_yields = 0;
	std::uint64_t sync_wakes = 0;
	std::uint64_t sync_sleep_wakes = 0;
	std::uint64_t ppu_slices = 0;
	std::uint64_t spu_slices = 0;
	std::uint64_t frame_flips = 0;
	std::uint64_t frame_run_ns = 0;
	std::uint64_t frame_max_gap_ns = 0;
	std::uint64_t frame_average_gap_ns = 0;
	std::uint64_t loop_frames = 0;
	std::uint64_t loop_presents = 0;
	std::uint64_t loop_late_frames = 0;
	std::uint64_t loop_paced_ns = 0;
};

inline double per_second(std::uint64_t count, std::uint64_t ns)
{
	return ns == 0 ? 0.0 : static_cast<double>(count) * 1'000'000'000.0 / static_cast<double>(ns);
}

inline double work_share(std::uint64_t part, std::uint64_t total)
{
	return total == 0 ? 0.0 : static_cast<double>(part) / static_cast<double>(total);
}

inline std::string to_performance_stats_json(const PerformanceStats& s)
{
	const std::uint64_t dma_bytes =
	    s.spu_dma_get_bytes + s.spu_dma_put_bytes + s.spu_dma_zero_bytes;
	const std::uint64_t workload_steps = s.ppu_steps + s.spu_steps + s.callback_steps;
	const std::uint64_t cpu_steps = s.ppu_steps + s.spu_steps;
	std::ostringstream out;
	out.setf(std::ios::fixed);
	out.precision(6);
	out << "{\"throughput\":{\"ppu_steps\":" << s.ppu_steps
	    << ",\"spu_steps\":" << s.spu_steps
	    << ",\"callback_steps\":" << s.callback_steps
	    << ",\"ppu_steps_per_guest_second\":" << per_second(s.ppu_steps, s.guest_time_ns)
	    << ",\"spu_steps_per_guest_second\":" << per_second(s.spu_steps, s.guest_time_ns)
	    << "},\"workload\":{\"latency_ns\":" << s.workload_latency_ns
	    << ",\"steps\":" << workload_steps
	    << "},\"dma\":{\"get_bytes\":" << s.spu_dma_get_bytes
	    << ",\"put_bytes\":" << s.spu_dma_put_bytes
	    << ",\"zero_bytes\":" << s.spu_dma_zero_bytes
	    << ",\"transfers\":" << s.spu_dma_transfers
	    << ",\"faults\":" << s.spu_dma_faults
	    << ",\"bytes_per_guest_second\":" << per_second(dma_bytes, s.guest_time_ns)
	    << "},\"memory\":{\"proxy_bytes\":" << s.memory_proxy_bytes
	    << ",\"proxy_bytes_per_guest_second\":"
	    << per_second(s.memory_proxy_bytes, s.guest_time_ns)
	    << "},\"synchronization\":{\"blocks\":" << s.sync_blocks
	    << ",\"yields\":" << s.sync_yields
	    << ",\"wakes\":" << s.sync_wakes
	    << ",\"sleep_wakes\":" << s.sync_sleep_wakes
	    << "},\"frame\":{\"flips\":" << s.frame_flips
	    << ",\"run_ns\":" << s.frame_run_ns
	    << ",\"max_gap_ns\":" << s.frame_max_gap_ns
	    << ",\"average_gap_ns\":" << s.frame_average_gap_ns
	    << "},\"loop\":{\"frames\":" << s.loop_frames
	    << ",\"presents\":" << s.loop_presents
	    << ",\"late_frames\":" << s.loop_late_frames
	    << ",\"paced_ns\":" << s.loop_paced_ns
	    << "},\"utilization\":{\"ppu_work_share\":" << work_share(s.ppu_steps, cpu_steps)
	    << ",\"spu_work_share\":" << work_share(s.spu_steps, cpu_steps)
	    << ",\"loop_present_share\":" << work_share(s.loop_presents, s.loop_frames)
	    << "}}";
	return out.str();
}

}
