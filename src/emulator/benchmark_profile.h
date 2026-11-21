#pragma once

#include "performance_stats.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace cellforge {

struct BenchmarkIdentity
{
	std::string label;
	std::string image;
	std::uint64_t max_steps = 0;
	std::uint64_t run_frames = 0;
};

struct BenchmarkSnapshot
{
	BenchmarkIdentity identity;
	PerformanceStats performance;
};

struct BenchmarkBaselineRow
{
	std::string label;
	std::string image;
	std::uint64_t max_steps = 0;
	std::uint64_t ppu_steps = 0;
	std::uint64_t spu_steps = 0;
	std::uint64_t dma_transfers = 0;
	std::uint64_t frame_flips = 0;
	std::uint64_t guest_time_ns = 0;
};

struct BenchmarkComparison
{
	std::string baseline;
	std::string status;
	std::int64_t ppu_steps_delta = 0;
	std::int64_t spu_steps_delta = 0;
	std::int64_t dma_transfers_delta = 0;
	std::int64_t frame_flips_delta = 0;
	std::int64_t guest_time_ns_delta = 0;
};

struct BenchmarkThresholdRow
{
	std::string label;
	std::uint64_t ppu_steps = 0;
	std::uint64_t spu_steps = 0;
	std::uint64_t dma_transfers = 0;
	std::uint64_t frame_flips = 0;
	std::uint64_t guest_time_ns = 0;
};

struct BenchmarkThresholdViolation
{
	std::string metric;
	std::int64_t delta = 0;
	std::uint64_t limit = 0;
};

struct BenchmarkThresholdResult
{
	std::string baseline;
	std::string status;
	std::vector<BenchmarkThresholdViolation> violations;
};

inline std::string benchmark_json_escape(const std::string& value)
{
	std::string out;
	for (unsigned char c : value)
	{
		switch (c)
		{
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20)
			{
				char buffer[7];
				std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
				out += buffer;
			}
			else
			{
				out += static_cast<char>(c);
			}
		}
	}
	return out;
}

inline std::string benchmark_label_from_image(const std::string& image)
{
	const std::size_t slash = image.find_last_of("/\\");
	const std::string file = slash == std::string::npos ? image : image.substr(slash + 1);
	const std::size_t dot = file.find_last_of('.');
	const std::string stem = dot == std::string::npos ? file : file.substr(0, dot);
	return stem.empty() ? file : stem;
}

inline BenchmarkSnapshot make_benchmark_snapshot(const BenchmarkIdentity& identity,
                                                 const PerformanceStats& performance)
{
	BenchmarkSnapshot snapshot;
	snapshot.identity = identity;
	snapshot.performance = performance;
	return snapshot;
}

inline bool benchmark_parse_u64(const std::string& text, std::uint64_t& value)
{
	if (text.empty())
	{
		return false;
	}
	std::uint64_t parsed = 0;
	for (char c : text)
	{
		if (c < '0' || c > '9')
		{
			return false;
		}
		const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
		if (parsed > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
		{
			return false;
		}
		parsed = parsed * 10 + digit;
	}
	value = parsed;
	return true;
}

inline bool load_benchmark_baselines(const std::string& path,
                                     std::vector<BenchmarkBaselineRow>& rows,
                                     std::string& error)
{
	rows.clear();
	error.clear();
	std::ifstream in(path);
	if (!in)
	{
		error = "could not open " + path;
		return false;
	}
	std::string line;
	bool first_line = true;
	while (std::getline(in, line))
	{
		if (!line.empty() && line.back() == '\r')
		{
			line.pop_back();
		}
		if (line.empty())
		{
			continue;
		}
		if (first_line)
		{
			first_line = false;
			if (line.rfind("label\t", 0) == 0)
			{
				continue;
			}
		}
		std::istringstream fields(line);
		std::string label;
		std::string image;
		std::string max_steps;
		std::string ppu_steps;
		std::string spu_steps;
		std::string dma_transfers;
		std::string frame_flips;
		std::string guest_time_ns;
		std::string extra;
		if (!std::getline(fields, label, '\t') ||
		    !std::getline(fields, image, '\t') ||
		    !std::getline(fields, max_steps, '\t') ||
		    !std::getline(fields, ppu_steps, '\t') ||
		    !std::getline(fields, spu_steps, '\t') ||
		    !std::getline(fields, dma_transfers, '\t') ||
		    !std::getline(fields, frame_flips, '\t') ||
		    !std::getline(fields, guest_time_ns, '\t') ||
		    std::getline(fields, extra, '\t'))
		{
			error = "malformed baseline row: " + line;
			return false;
		}
		if (label.empty() || image.empty())
		{
			error = "baseline row requires label and image: " + line;
			return false;
		}
		BenchmarkBaselineRow row;
		row.label = label;
		row.image = image;
		if (!benchmark_parse_u64(max_steps, row.max_steps) ||
		    !benchmark_parse_u64(ppu_steps, row.ppu_steps) ||
		    !benchmark_parse_u64(spu_steps, row.spu_steps) ||
		    !benchmark_parse_u64(dma_transfers, row.dma_transfers) ||
		    !benchmark_parse_u64(frame_flips, row.frame_flips) ||
		    !benchmark_parse_u64(guest_time_ns, row.guest_time_ns))
		{
			error = "baseline row has a non-numeric counter: " + line;
			return false;
		}
		rows.push_back(row);
	}
	return true;
}

inline const BenchmarkBaselineRow* find_benchmark_baseline(
    const std::vector<BenchmarkBaselineRow>& rows, const std::string& label)
{
	for (const BenchmarkBaselineRow& row : rows)
	{
		if (row.label == label)
		{
			return &row;
		}
	}
	return nullptr;
}

inline BenchmarkComparison compare_benchmark_snapshot(const BenchmarkSnapshot& snapshot,
                                                      const BenchmarkBaselineRow& baseline)
{
	BenchmarkComparison comparison;
	comparison.baseline = baseline.label;
	comparison.ppu_steps_delta =
	    static_cast<std::int64_t>(snapshot.performance.ppu_steps) -
	    static_cast<std::int64_t>(baseline.ppu_steps);
	comparison.spu_steps_delta =
	    static_cast<std::int64_t>(snapshot.performance.spu_steps) -
	    static_cast<std::int64_t>(baseline.spu_steps);
	comparison.dma_transfers_delta =
	    static_cast<std::int64_t>(snapshot.performance.spu_dma_transfers) -
	    static_cast<std::int64_t>(baseline.dma_transfers);
	comparison.frame_flips_delta =
	    static_cast<std::int64_t>(snapshot.performance.frame_flips) -
	    static_cast<std::int64_t>(baseline.frame_flips);
	comparison.guest_time_ns_delta =
	    static_cast<std::int64_t>(snapshot.performance.guest_time_ns) -
	    static_cast<std::int64_t>(baseline.guest_time_ns);
	comparison.status =
	    comparison.ppu_steps_delta == 0 && comparison.spu_steps_delta == 0 &&
	            comparison.dma_transfers_delta == 0 && comparison.frame_flips_delta == 0 &&
	            comparison.guest_time_ns_delta == 0
	        ? "match"
	        : "changed";
	return comparison;
}

inline const BenchmarkThresholdRow* find_benchmark_thresholds(
    const std::vector<BenchmarkThresholdRow>& rows, const std::string& label)
{
	for (const BenchmarkThresholdRow& row : rows)
	{
		if (row.label == label)
		{
			return &row;
		}
	}
	return nullptr;
}

inline bool load_benchmark_thresholds(const std::string& path,
                                      std::vector<BenchmarkThresholdRow>& rows,
                                      std::string& error)
{
	rows.clear();
	error.clear();
	std::ifstream in(path);
	if (!in)
	{
		error = "could not open " + path;
		return false;
	}
	std::string line;
	bool first_line = true;
	while (std::getline(in, line))
	{
		if (!line.empty() && line.back() == '\r')
		{
			line.pop_back();
		}
		if (line.empty())
		{
			continue;
		}
		if (first_line)
		{
			first_line = false;
			if (line.rfind("label\t", 0) == 0)
			{
				continue;
			}
		}
		std::istringstream fields(line);
		std::string label;
		std::string ppu_steps;
		std::string spu_steps;
		std::string dma_transfers;
		std::string frame_flips;
		std::string guest_time_ns;
		std::string extra;
		if (!std::getline(fields, label, '\t') ||
		    !std::getline(fields, ppu_steps, '\t') ||
		    !std::getline(fields, spu_steps, '\t') ||
		    !std::getline(fields, dma_transfers, '\t') ||
		    !std::getline(fields, frame_flips, '\t') ||
		    !std::getline(fields, guest_time_ns, '\t') ||
		    std::getline(fields, extra, '\t'))
		{
			error = "malformed threshold row: " + line;
			return false;
		}
		if (label.empty())
		{
			error = "threshold row requires label: " + line;
			return false;
		}
		BenchmarkThresholdRow row;
		row.label = label;
		if (!benchmark_parse_u64(ppu_steps, row.ppu_steps) ||
		    !benchmark_parse_u64(spu_steps, row.spu_steps) ||
		    !benchmark_parse_u64(dma_transfers, row.dma_transfers) ||
		    !benchmark_parse_u64(frame_flips, row.frame_flips) ||
		    !benchmark_parse_u64(guest_time_ns, row.guest_time_ns))
		{
			error = "threshold row has a non-numeric counter: " + line;
			return false;
		}
		if (find_benchmark_thresholds(rows, row.label) != nullptr)
		{
			error = "duplicate threshold label: " + row.label;
			return false;
		}
		rows.push_back(row);
	}
	return true;
}

inline BenchmarkThresholdResult evaluate_benchmark_thresholds(
    const BenchmarkComparison& comparison, const BenchmarkThresholdRow& thresholds)
{
	BenchmarkThresholdResult result;
	result.baseline = comparison.baseline;
	result.status = "pass";
	const std::int64_t deltas[] = {comparison.ppu_steps_delta, comparison.spu_steps_delta,
	                               comparison.dma_transfers_delta, comparison.frame_flips_delta,
	                               comparison.guest_time_ns_delta};
	const std::uint64_t limits[] = {thresholds.ppu_steps, thresholds.spu_steps,
	                                thresholds.dma_transfers, thresholds.frame_flips,
	                                thresholds.guest_time_ns};
	const char* metrics[] = {"ppu_steps", "spu_steps", "dma_transfers", "frame_flips",
	                         "guest_time_ns"};
	for (std::size_t i = 0; i < 5; ++i)
	{
		if (deltas[i] > 0 && static_cast<std::uint64_t>(deltas[i]) > limits[i])
		{
			BenchmarkThresholdViolation violation;
			violation.metric = metrics[i];
			violation.delta = deltas[i];
			violation.limit = limits[i];
			result.violations.push_back(violation);
		}
	}
	if (!result.violations.empty())
	{
		result.status = "regression";
	}
	return result;
}

inline std::string to_benchmark_snapshot_json(const BenchmarkSnapshot& snapshot)
{
	const PerformanceStats& s = snapshot.performance;
	const std::uint64_t dma_bytes =
	    s.spu_dma_get_bytes + s.spu_dma_put_bytes + s.spu_dma_zero_bytes;
	std::ostringstream out;
	out.setf(std::ios::fixed);
	out.precision(6);
	out << "{\"schema\":1,\"identity\":{\"label\":\""
	    << benchmark_json_escape(snapshot.identity.label)
	    << "\",\"image\":\"" << benchmark_json_escape(snapshot.identity.image)
	    << "\",\"max_steps\":" << snapshot.identity.max_steps
	    << ",\"run_frames\":" << snapshot.identity.run_frames
	    << "},\"subsystems\":{\"ppu\":{\"steps\":" << s.ppu_steps
	    << ",\"slices\":" << s.ppu_slices
	    << ",\"steps_per_guest_second\":" << per_second(s.ppu_steps, s.guest_time_ns)
	    << "},\"spu\":{\"steps\":" << s.spu_steps
	    << ",\"slices\":" << s.spu_slices
	    << ",\"steps_per_guest_second\":" << per_second(s.spu_steps, s.guest_time_ns)
	    << "},\"scheduler\":{\"ppu_slices\":" << s.ppu_slices
	    << ",\"spu_slices\":" << s.spu_slices
	    << "},\"memory\":{\"dma_bytes\":" << dma_bytes
	    << ",\"dma_transfers\":" << s.spu_dma_transfers
	    << ",\"dma_faults\":" << s.spu_dma_faults
	    << ",\"proxy_bytes\":" << s.memory_proxy_bytes
	    << "},\"rsx\":{\"flips\":" << s.frame_flips
	    << ",\"run_ns\":" << s.frame_run_ns
	    << ",\"max_gap_ns\":" << s.frame_max_gap_ns
	    << ",\"average_gap_ns\":" << s.frame_average_gap_ns
	    << "},\"system\":{\"callbacks\":" << s.callback_steps
	    << ",\"blocks\":" << s.sync_blocks
	    << ",\"yields\":" << s.sync_yields
	    << ",\"wakes\":" << s.sync_wakes
	    << ",\"sleep_wakes\":" << s.sync_sleep_wakes
	    << "},\"host_loop\":{\"frames\":" << s.loop_frames
	    << ",\"presents\":" << s.loop_presents
	    << ",\"late_frames\":" << s.loop_late_frames
	    << ",\"paced_ns\":" << s.loop_paced_ns
	    << "}},\"totals\":{\"steps\":"
	    << s.ppu_steps + s.spu_steps + s.callback_steps
	    << ",\"guest_time_ns\":" << s.guest_time_ns
	    << ",\"workload_latency_ns\":" << s.workload_latency_ns
	    << ",\"dma_bytes\":" << dma_bytes
	    << ",\"proxy_bytes\":" << s.memory_proxy_bytes
	    << ",\"frame_flips\":" << s.frame_flips
	    << ",\"loop_frames\":" << s.loop_frames
	    << "},\"performance\":" << to_performance_stats_json(s) << "}";
	return out.str();
}

inline std::string to_benchmark_comparison_json(const BenchmarkComparison& comparison)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"baseline\":\""
	    << benchmark_json_escape(comparison.baseline)
	    << "\",\"status\":\"" << benchmark_json_escape(comparison.status)
	    << "\",\"deltas\":{\"ppu_steps\":" << comparison.ppu_steps_delta
	    << ",\"spu_steps\":" << comparison.spu_steps_delta
	    << ",\"dma_transfers\":" << comparison.dma_transfers_delta
	    << ",\"frame_flips\":" << comparison.frame_flips_delta
	    << ",\"guest_time_ns\":" << comparison.guest_time_ns_delta
	    << "}}";
	return out.str();
}

inline std::string to_benchmark_threshold_json(const BenchmarkThresholdResult& result)
{
	std::ostringstream out;
	out << "{\"schema\":1,\"baseline\":\"" << benchmark_json_escape(result.baseline)
	    << "\",\"status\":\"" << benchmark_json_escape(result.status)
	    << "\",\"violations\":[";
	for (std::size_t i = 0; i < result.violations.size(); ++i)
	{
		const BenchmarkThresholdViolation& violation = result.violations[i];
		if (i != 0)
		{
			out << ',';
		}
		out << "{\"metric\":\"" << benchmark_json_escape(violation.metric)
		    << "\",\"delta\":" << violation.delta << ",\"limit\":" << violation.limit << '}';
	}
	out << "]}";
	return out.str();
}

inline std::string to_benchmark_report_json(const BenchmarkSnapshot& snapshot,
                                            const BenchmarkComparison* comparison,
                                            const BenchmarkThresholdResult* thresholds = nullptr)
{
	std::string out = "{\"schema\":1,\"snapshot\":" + to_benchmark_snapshot_json(snapshot);
	if (comparison != nullptr)
	{
		out += ",\"comparison\":" + to_benchmark_comparison_json(*comparison);
	}
	if (thresholds != nullptr)
	{
		out += ",\"thresholds\":" + to_benchmark_threshold_json(*thresholds);
	}
	out += "}";
	return out;
}

}
