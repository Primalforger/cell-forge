#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "trace.h"

namespace cellforge::debug {

inline constexpr std::uint32_t kReplaySchema = 1;
inline constexpr std::size_t kReplayInputAxes = 6;

enum class ReplayMode : std::uint8_t
{
	Off,
	Record,
	Playback,
};

struct ReplayInput
{
	std::uint32_t source = 0;
	std::uint64_t tick = 0;
	bool available = true;
	std::string name;
	std::uint16_t vendor_id = 0;
	std::uint16_t product_id = 0;
	bool has_accel = false;
	bool has_gyro = false;
	bool has_rumble = false;
	std::uint32_t buttons = 0;
	std::array<std::int16_t, kReplayInputAxes> axes{};
	std::array<std::uint32_t, 3> accel_bits{};
	std::array<std::uint32_t, 3> gyro_bits{};
};

struct ReplaySummary
{
	std::uint64_t steps = 0;
	std::uint32_t final_pc = 0;
	std::int32_t exit_code = 0;
	bool halted = false;
	bool exited = false;
	bool step_limit = false;
	bool stopped = false;
	bool illegal = false;
	std::uint64_t rsx_flip_count = 0;
	std::uint64_t trace_digest = 0;
	std::uint64_t digest = 0;
};

struct ReplaySession
{
	std::uint32_t schema = kReplaySchema;
	std::string id = "manual";
	std::string image;
	std::string image_kind = "elf";
	std::uint64_t image_hash = 0;
	std::string title_id;
	std::uint64_t storage_hash = 0;
	std::uint64_t max_steps = 0;
	std::uint64_t clock_sec = 0;
	std::uint64_t clock_nsec = 0;
	std::uint64_t step_time_ns = 1;
	std::uint64_t trace_entries = 1024;
	std::vector<ReplayInput> inputs;
	ReplaySummary expected;
};

struct ReplayConfig
{
	ReplayMode mode = ReplayMode::Off;
	ReplaySession session;
	std::vector<ReplayInput>* recording = nullptr;
};

inline std::uint64_t replay_hash(std::string_view data)
{
	std::uint64_t hash = 1469598103934665603ull;
	for (const unsigned char byte : data)
	{
		hash ^= byte;
		hash *= 1099511628211ull;
	}
	return hash;
}

inline std::string hex_u64(std::uint64_t value)
{
	std::ostringstream out;
	out << std::hex << std::setw(16) << std::setfill('0') << value;
	return out.str();
}

inline bool parse_hex_u64(const std::string& text, std::uint64_t& value)
{
	if (text.empty())
	{
		return false;
	}
	try
	{
		std::size_t used = 0;
		const auto parsed = std::stoull(text, &used, 16);
		if (used != text.size())
		{
			return false;
		}
		value = parsed;
		return true;
	}
	catch (...)
	{
		return false;
	}
}

inline bool parse_dec_u64(const std::string& text, std::uint64_t& value)
{
	if (text.empty())
	{
		return false;
	}
	try
	{
		std::size_t used = 0;
		const auto parsed = std::stoull(text, &used, 10);
		if (used != text.size())
		{
			return false;
		}
		value = parsed;
		return true;
	}
	catch (...)
	{
		return false;
	}
}

inline bool parse_dec_u32(const std::string& text, std::uint32_t& value)
{
	std::uint64_t parsed = 0;
	if (!parse_dec_u64(text, parsed) || parsed > 0xffffffffull)
	{
		return false;
	}
	value = static_cast<std::uint32_t>(parsed);
	return true;
}

inline std::string replay_summary_text(const ReplaySummary& summary)
{
	std::ostringstream out;
	out << summary.steps << ':' << summary.final_pc << ':' << summary.exit_code << ':'
	    << (summary.halted ? 1 : 0) << (summary.exited ? 1 : 0)
	    << (summary.step_limit ? 1 : 0) << (summary.stopped ? 1 : 0)
	    << (summary.illegal ? 1 : 0) << ':' << summary.rsx_flip_count << ':'
	    << hex_u64(summary.trace_digest);
	return out.str();
}

inline std::uint64_t replay_summary_digest(const ReplaySummary& summary)
{
	return replay_hash(replay_summary_text(summary));
}

inline std::string replay_mismatch(const ReplaySession& expected, const ReplaySession& actual)
{
	if (expected.image_hash != 0 && expected.image_hash != actual.image_hash)
	{
		return "image hash";
	}
	if (!expected.title_id.empty() && expected.title_id != actual.title_id)
	{
		return "title id";
	}
	if (expected.storage_hash != 0 && expected.storage_hash != actual.storage_hash)
	{
		return "storage seed hash";
	}
	if (expected.max_steps != 0 && expected.max_steps != actual.max_steps)
	{
		return "step budget";
	}
	if (expected.clock_sec != actual.clock_sec || expected.clock_nsec != actual.clock_nsec)
	{
		return "clock";
	}
	if (expected.step_time_ns != actual.step_time_ns)
	{
		return "step time";
	}
	const ReplaySummary& a = expected.expected;
	const ReplaySummary& b = actual.expected;
	if (a.steps != b.steps)
	{
		return "retired steps";
	}
	if (a.final_pc != b.final_pc)
	{
		return "final pc";
	}
	if (a.exit_code != b.exit_code)
	{
		return "exit code";
	}
	if (a.halted != b.halted || a.exited != b.exited || a.step_limit != b.step_limit ||
	    a.stopped != b.stopped || a.illegal != b.illegal)
	{
		return "execution outcome";
	}
	if (a.rsx_flip_count != b.rsx_flip_count)
	{
		return "RSX flip count";
	}
	if (a.trace_digest != b.trace_digest || a.digest != b.digest)
	{
		return "syscall/DMA/scheduler trace digest";
	}
	return {};
}

inline std::string sanitize_replay_name(const std::string& name)
{
	std::string out = name;
	for (char& c : out)
	{
		if (c == '|' || c == '\r' || c == '\n')
		{
			c = '_';
		}
	}
	return out;
}

inline std::string to_replay_text(const ReplaySession& session)
{
	std::ostringstream out;
	out << "cellforge-replay-v" << session.schema << '\n';
	out << "id=" << session.id << '\n';
	out << "image=" << session.image << '\n';
	out << "image_kind=" << session.image_kind << '\n';
	out << "image_hash=" << hex_u64(session.image_hash) << '\n';
	out << "title_id=" << session.title_id << '\n';
	out << "storage_hash=" << hex_u64(session.storage_hash) << '\n';
	out << "max_steps=" << session.max_steps << '\n';
	out << "clock_sec=" << session.clock_sec << '\n';
	out << "clock_nsec=" << session.clock_nsec << '\n';
	out << "step_time_ns=" << session.step_time_ns << '\n';
	out << "trace_entries=" << session.trace_entries << '\n';
	out << "expected_steps=" << session.expected.steps << '\n';
	out << "expected_final_pc=" << session.expected.final_pc << '\n';
	out << "expected_exit_code=" << static_cast<std::uint32_t>(session.expected.exit_code) << '\n';
	out << "expected_halted=" << (session.expected.halted ? 1 : 0) << '\n';
	out << "expected_exited=" << (session.expected.exited ? 1 : 0) << '\n';
	out << "expected_step_limit=" << (session.expected.step_limit ? 1 : 0) << '\n';
	out << "expected_stopped=" << (session.expected.stopped ? 1 : 0) << '\n';
	out << "expected_illegal=" << (session.expected.illegal ? 1 : 0) << '\n';
	out << "expected_rsx_flip_count=" << session.expected.rsx_flip_count << '\n';
	out << "expected_trace_digest=" << hex_u64(session.expected.trace_digest) << '\n';
	out << "expected_digest=" << hex_u64(session.expected.digest) << '\n';
	for (const ReplayInput& input : session.inputs)
	{
		const std::uint64_t capabilities = (input.has_accel ? 1ull : 0ull) |
		                                   (input.has_gyro ? 2ull : 0ull) |
		                                   (input.has_rumble ? 4ull : 0ull);
		out << "input=" << input.source << '|' << input.tick << '|' << (input.available ? 1 : 0)
		    << '|' << input.vendor_id << '|' << input.product_id << '|' << capabilities << '|'
		    << input.buttons << '|';
		for (std::size_t i = 0; i < input.axes.size(); ++i)
		{
			if (i != 0)
			{
				out << ',';
			}
			out << input.axes[i];
		}
		out << '|';
		for (std::size_t i = 0; i < input.accel_bits.size(); ++i)
		{
			if (i != 0)
			{
				out << ',';
			}
			out << hex_u64(input.accel_bits[i]);
		}
		out << '|';
		for (std::size_t i = 0; i < input.gyro_bits.size(); ++i)
		{
			if (i != 0)
			{
				out << ',';
			}
			out << hex_u64(input.gyro_bits[i]);
		}
		out << '|' << sanitize_replay_name(input.name) << '\n';
	}
	return out.str();
}

namespace detail {

inline std::vector<std::string> split_tokens(const std::string& text, char delimiter)
{
	std::vector<std::string> tokens;
	std::size_t start = 0;
	while (true)
	{
		const std::size_t end = text.find(delimiter, start);
		tokens.push_back(text.substr(start, end == std::string::npos ? end : end - start));
		if (end == std::string::npos)
		{
			break;
		}
		start = end + 1;
	}
	return tokens;
}

inline bool parse_bool_token(const std::string& text, bool& value)
{
	if (text == "0")
	{
		value = false;
		return true;
	}
	if (text == "1")
	{
		value = true;
		return true;
	}
	return false;
}

inline bool parse_hex_array(const std::string& text, std::uint32_t* out, std::size_t count)
{
	const std::vector<std::string> tokens = split_tokens(text, ',');
	if (tokens.size() != count)
	{
		return false;
	}
	for (std::size_t i = 0; i < count; ++i)
	{
		std::uint64_t value = 0;
		if (!parse_hex_u64(tokens[i], value) || value > 0xffffffffull)
		{
			return false;
		}
		out[i] = static_cast<std::uint32_t>(value);
	}
	return true;
}

inline bool parse_axes(const std::string& text, std::array<std::int16_t, kReplayInputAxes>& axes)
{
	const std::vector<std::string> tokens = split_tokens(text, ',');
	if (tokens.size() != axes.size())
	{
		return false;
	}
	for (std::size_t i = 0; i < axes.size(); ++i)
	{
		try
		{
			std::size_t used = 0;
			const auto parsed = std::stoll(tokens[i], &used, 10);
			if (used != tokens[i].size() || parsed < -32768 || parsed > 32767)
			{
				return false;
			}
			axes[i] = static_cast<std::int16_t>(parsed);
		}
		catch (...)
		{
			return false;
		}
	}
	return true;
}

inline bool parse_input_line(const std::string& text, ReplayInput& input)
{
	const std::vector<std::string> fields = split_tokens(text, '|');
	if (fields.size() != 11)
	{
		return false;
	}
	std::uint64_t source = 0;
	std::uint64_t tick = 0;
	std::uint64_t vendor = 0;
	std::uint64_t product = 0;
	std::uint64_t caps = 0;
	std::uint64_t buttons = 0;
	if (!parse_dec_u64(fields[0], source) || source > 0xffffffffull ||
	    !parse_dec_u64(fields[1], tick) || !parse_bool_token(fields[2], input.available) ||
	    !parse_dec_u64(fields[3], vendor) || vendor > 0xffffull ||
	    !parse_dec_u64(fields[4], product) || product > 0xffffull ||
	    !parse_dec_u64(fields[5], caps) || caps > 7ull || !parse_dec_u64(fields[6], buttons) ||
	    buttons > 0xffffffffull || !parse_axes(fields[7], input.axes) ||
	    !parse_hex_array(fields[8], input.accel_bits.data(), input.accel_bits.size()) ||
	    !parse_hex_array(fields[9], input.gyro_bits.data(), input.gyro_bits.size()))
	{
		return false;
	}
	input.source = static_cast<std::uint32_t>(source);
	input.tick = tick;
	input.vendor_id = static_cast<std::uint16_t>(vendor);
	input.product_id = static_cast<std::uint16_t>(product);
	input.has_accel = (caps & 1) != 0;
	input.has_gyro = (caps & 2) != 0;
	input.has_rumble = (caps & 4) != 0;
	input.buttons = static_cast<std::uint32_t>(buttons);
	input.name = fields[10];
	return true;
}

} // namespace detail

inline bool parse_replay_text(std::string_view text, ReplaySession& session, std::string& error)
{
	std::istringstream stream{std::string(text)};
	std::string line;
	if (!std::getline(stream, line))
	{
		error = "unsupported replay package header";
		return false;
	}
	if (!line.empty() && line.back() == '\r')
	{
		line.pop_back();
	}
	if (line != "cellforge-replay-v1")
	{
		error = "unsupported replay package header";
		return false;
	}
	session = ReplaySession{};
	while (std::getline(stream, line))
	{
		if (!line.empty() && line.back() == '\r')
		{
			line.pop_back();
		}
		if (line.empty())
		{
			continue;
		}
		const std::size_t equals = line.find('=');
		if (equals == std::string::npos)
		{
			error = "malformed replay package line";
			return false;
		}
		const std::string key = line.substr(0, equals);
		const std::string value = line.substr(equals + 1);
		if (key == "input")
		{
			ReplayInput input;
			if (!detail::parse_input_line(value, input))
			{
				error = "malformed replay input";
				return false;
			}
			session.inputs.push_back(input);
			continue;
		}
		std::uint64_t number = 0;
		std::uint32_t small = 0;
		bool flag = false;
		if (key == "id")
		{
			session.id = value;
		}
		else if (key == "image")
		{
			session.image = value;
		}
		else if (key == "image_kind")
		{
			session.image_kind = value;
		}
		else if (key == "title_id")
		{
			session.title_id = value;
		}
		else if (key == "image_hash")
		{
			if (!parse_hex_u64(value, number))
			{
				error = "malformed image hash";
				return false;
			}
			session.image_hash = number;
		}
		else if (key == "storage_hash")
		{
			if (!parse_hex_u64(value, number))
			{
				error = "malformed storage hash";
				return false;
			}
			session.storage_hash = number;
		}
		else if (key == "max_steps")
		{
			if (!parse_dec_u64(value, session.max_steps))
			{
				error = "malformed step budget";
				return false;
			}
		}
		else if (key == "clock_sec")
		{
			if (!parse_dec_u64(value, session.clock_sec))
			{
				error = "malformed clock seconds";
				return false;
			}
		}
		else if (key == "clock_nsec")
		{
			if (!parse_dec_u64(value, session.clock_nsec))
			{
				error = "malformed clock nanoseconds";
				return false;
			}
		}
		else if (key == "step_time_ns")
		{
			if (!parse_dec_u64(value, session.step_time_ns))
			{
				error = "malformed step time";
				return false;
			}
		}
		else if (key == "trace_entries")
		{
			if (!parse_dec_u64(value, number) || number == 0 || number > kMaxTraceEntries)
			{
				error = "malformed replay trace capacity";
				return false;
			}
			session.trace_entries = static_cast<std::size_t>(number);
		}
		else if (key == "expected_steps")
		{
			if (!parse_dec_u64(value, session.expected.steps))
			{
				error = "malformed expected steps";
				return false;
			}
		}
		else if (key == "expected_final_pc")
		{
			if (!parse_dec_u32(value, small))
			{
				error = "malformed expected PC";
				return false;
			}
			session.expected.final_pc = small;
		}
		else if (key == "expected_exit_code")
		{
			if (!parse_dec_u32(value, small))
			{
				error = "malformed expected exit code";
				return false;
			}
			session.expected.exit_code = static_cast<std::int32_t>(small);
		}
		else if (key == "expected_rsx_flip_count")
		{
			if (!parse_dec_u64(value, session.expected.rsx_flip_count))
			{
				error = "malformed expected flip count";
				return false;
			}
		}
		else if (key == "expected_trace_digest")
		{
			if (!parse_hex_u64(value, session.expected.trace_digest))
			{
				error = "malformed trace digest";
				return false;
			}
		}
		else if (key == "expected_digest")
		{
			if (!parse_hex_u64(value, session.expected.digest))
			{
				error = "malformed expected digest";
				return false;
			}
		}
		else if (key == "expected_halted")
		{
			if (!detail::parse_bool_token(value, flag))
			{
				error = "malformed expected outcome";
				return false;
			}
			session.expected.halted = flag;
		}
		else if (key == "expected_exited")
		{
			if (!detail::parse_bool_token(value, flag))
			{
				error = "malformed expected outcome";
				return false;
			}
			session.expected.exited = flag;
		}
		else if (key == "expected_step_limit")
		{
			if (!detail::parse_bool_token(value, flag))
			{
				error = "malformed expected outcome";
				return false;
			}
			session.expected.step_limit = flag;
		}
		else if (key == "expected_stopped")
		{
			if (!detail::parse_bool_token(value, flag))
			{
				error = "malformed expected outcome";
				return false;
			}
			session.expected.stopped = flag;
		}
		else if (key == "expected_illegal")
		{
			if (!detail::parse_bool_token(value, flag))
			{
				error = "malformed expected outcome";
				return false;
			}
			session.expected.illegal = flag;
		}
	}
	return true;
}

} // namespace cellforge::debug
