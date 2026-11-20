#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace cellforge::debug {

inline constexpr std::size_t kDefaultTraceEntries = 256;
inline constexpr std::size_t kMaxTraceEntries = 65536;

enum class Stream : std::size_t
{
	Ppu = 0,
	Spu = 1,
	Dma = 2,
	Mailbox = 3,
	Syscall = 4,
	Rsx = 5,
	Count = 6,
};

enum class TraceField : std::uint8_t
{
	A,
	B,
	C,
	D,
	Detail,
};

inline const char* trace_field_name(TraceField field)
{
	switch (field)
	{
	case TraceField::A: return "a";
	case TraceField::B: return "b";
	case TraceField::C: return "c";
	case TraceField::D: return "d";
	case TraceField::Detail: return "detail";
	default: return "unknown";
	}
}

struct TraceFilter
{
	TraceField field = TraceField::A;
	bool has_min = false;
	bool has_max = false;
	std::uint32_t min = 0;
	std::uint32_t max = 0;
	std::string text;

	bool matches(std::uint32_t a, std::uint32_t b, std::uint32_t c,
	             std::uint32_t d, const std::string& detail) const
	{
		if (field == TraceField::Detail)
		{
			return detail.find(text) != std::string::npos;
		}
		std::uint32_t value = 0;
		switch (field)
		{
		case TraceField::A: value = a; break;
		case TraceField::B: value = b; break;
		case TraceField::C: value = c; break;
		case TraceField::D: value = d; break;
		default: value = d; break;
		}
		return (!has_min || value >= min) && (!has_max || value <= max);
	}

	std::string to_string() const
	{
		std::ostringstream out;
		out << trace_field_name(field) << '=';
		if (field == TraceField::Detail)
		{
			out << text;
			return out.str();
		}
		out << "0x" << std::hex << min;
		if (!has_min || !has_max || min != max)
		{
			out << ":0x" << max;
		}
		return out.str();
	}
};

struct TraceConfig
{
	bool ppu = false;
	bool spu = false;
	bool dma = false;
	bool mailbox = false;
	bool syscall = false;
	bool rsx = false;
	std::size_t entries = kDefaultTraceEntries;
	std::vector<TraceFilter> filters;

	bool any() const
	{
		return ppu || spu || dma || mailbox || syscall || rsx;
	}

	bool matches(std::uint32_t a, std::uint32_t b, std::uint32_t c,
	             std::uint32_t d, const std::string& detail) const
	{
		for (const TraceFilter& filter : filters)
		{
			if (!filter.matches(a, b, c, d, detail))
			{
				return false;
			}
		}
		return true;
	}
};

struct TraceEntry
{
	std::uint64_t seq = 0;
	std::uint32_t a = 0;
	std::uint32_t b = 0;
	std::uint32_t c = 0;
	std::uint32_t d = 0;
	std::string detail;
};

inline const char* stream_name(Stream stream)
{
	switch (stream)
	{
	case Stream::Ppu: return "ppu";
	case Stream::Spu: return "spu";
	case Stream::Dma: return "dma";
	case Stream::Mailbox: return "mailbox";
	case Stream::Syscall: return "syscall";
	case Stream::Rsx: return "rsx";
	default: return "unknown";
	}
}

inline void append_json_string(std::ostream& out, const std::string& value)
{
	out << '"';
	for (const unsigned char ch : value)
	{
		switch (ch)
		{
		case '"': out << "\\\""; break;
		case '\\': out << "\\\\"; break;
		case '\b': out << "\\b"; break;
		case '\f': out << "\\f"; break;
		case '\n': out << "\\n"; break;
		case '\r': out << "\\r"; break;
		case '\t': out << "\\t"; break;
		default:
			if (ch < 0x20)
			{
				static constexpr char kHex[] = "0123456789abcdef";
				out << "\\u00" << kHex[(ch >> 4) & 0xf] << kHex[ch & 0xf];
			}
			else
			{
				out << static_cast<char>(ch);
			}
			break;
		}
	}
	out << '"';
}

class TraceBuffer
{
public:
	TraceBuffer() = default;

	explicit TraceBuffer(std::size_t capacity) : capacity_(capacity)
	{
	}

	void set_capacity(std::size_t capacity)
	{
		capacity_ = capacity;
		if (entries_.size() > capacity_)
		{
			entries_.erase(entries_.begin(),
			               entries_.begin() + static_cast<std::ptrdiff_t>(entries_.size() - capacity_));
		}
	}

	void clear()
	{
		entries_.clear();
		total_ = 0;
		dropped_ = 0;
		filtered_ = 0;
	}

	void push(const TraceEntry& entry)
	{
		++total_;
		if (entries_.size() < capacity_)
		{
			entries_.push_back(entry);
			return;
		}
		++dropped_;
		entries_.erase(entries_.begin());
		entries_.push_back(entry);
	}

	void record_filtered()
	{
		++filtered_;
	}

	std::uint64_t total() const { return total_; }
	std::uint64_t dropped() const { return dropped_; }
	std::uint64_t filtered() const { return filtered_; }
	std::size_t capacity() const { return capacity_; }
	const std::vector<TraceEntry>& entries() const { return entries_; }

	std::string to_json() const
	{
		std::ostringstream out;
		out << "{\"total\":" << total_ << ",\"dropped\":" << dropped_
		    << ",\"filtered\":" << filtered_
		    << ",\"truncated\":" << (dropped_ != 0 ? "true" : "false") << ",\"entries\":[";
		for (std::size_t i = 0; i < entries_.size(); ++i)
		{
			if (i != 0)
			{
				out << ',';
			}
			const TraceEntry& entry = entries_[i];
			out << "{\"seq\":" << entry.seq << ",\"a\":" << entry.a << ",\"b\":" << entry.b
			    << ",\"c\":" << entry.c << ",\"d\":" << entry.d << ",\"detail\":";
			append_json_string(out, entry.detail);
			out << '}';
		}
		out << "]}";
		return out.str();
	}

private:
	std::vector<TraceEntry> entries_;
	std::size_t capacity_ = kDefaultTraceEntries;
	std::uint64_t total_ = 0;
	std::uint64_t dropped_ = 0;
	std::uint64_t filtered_ = 0;
};

class TraceRecorder
{
public:
	explicit TraceRecorder(TraceConfig config = {}) : config_(config)
	{
		for (TraceBuffer& stream : streams_)
		{
			stream.set_capacity(config_.entries);
		}
	}

	const TraceConfig& config() const { return config_; }

	bool enabled(Stream stream) const
	{
		switch (stream)
		{
		case Stream::Ppu: return config_.ppu;
		case Stream::Spu: return config_.spu;
		case Stream::Dma: return config_.dma;
		case Stream::Mailbox: return config_.mailbox;
		case Stream::Syscall: return config_.syscall;
		case Stream::Rsx: return config_.rsx;
		default: return false;
		}
	}

	void record(Stream stream, std::uint32_t a, std::uint32_t b, std::uint32_t c,
	            std::uint32_t d, std::string detail = {})
	{
		if (!enabled(stream))
		{
			return;
		}
		const std::size_t index = static_cast<std::size_t>(stream);
		if (!config_.matches(a, b, c, d, detail))
		{
			streams_[index].record_filtered();
			return;
		}
		TraceEntry entry;
		entry.seq = next_seq_++;
		entry.a = a;
		entry.b = b;
		entry.c = c;
		entry.d = d;
		entry.detail = std::move(detail);
		streams_[index].push(entry);
	}

	const TraceBuffer& buffer(Stream stream) const
	{
		return streams_[static_cast<std::size_t>(stream)];
	}

	void clear()
	{
		next_seq_ = 0;
		for (TraceBuffer& stream : streams_)
		{
			stream.clear();
		}
	}

	std::string to_json(const std::string& rsx_json = {}) const
	{
		std::ostringstream out;
		out << "{\"schema\":1,\"capacity\":" << config_.entries << ",\"streams\":{";
		for (std::size_t i = 0; i < static_cast<std::size_t>(Stream::Count); ++i)
		{
			if (i != 0)
			{
				out << ',';
			}
			out << '"' << stream_name(static_cast<Stream>(i)) << "\":";
			out << streams_[i].to_json();
		}
		out << ",\"filters\":[";
		for (std::size_t i = 0; i < config_.filters.size(); ++i)
		{
			if (i != 0)
			{
				out << ',';
			}
			append_json_string(out, config_.filters[i].to_string());
		}
		out << ']';
		if (config_.rsx && !rsx_json.empty())
		{
			out << ",\"rsx\":" << rsx_json;
		}
		out << "}}";
		return out.str();
	}

private:
	TraceConfig config_;
	std::array<TraceBuffer, static_cast<std::size_t>(Stream::Count)> streams_;
	std::uint64_t next_seq_ = 0;
};

} // namespace cellforge::debug
