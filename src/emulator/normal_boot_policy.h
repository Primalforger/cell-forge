#pragma once

#include "emulator.h"

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace cellforge {

enum class NormalBootSource : std::uint8_t
{
	elf,
	self,
	iso,
};

inline NormalBootSource normal_boot_source(const BootResult& result)
{
	if (result.was_iso)
	{
		return NormalBootSource::iso;
	}
	if (result.was_self)
	{
		return NormalBootSource::self;
	}
	return NormalBootSource::elf;
}

inline std::string_view normal_boot_source_text(NormalBootSource source)
{
	switch (source)
	{
	case NormalBootSource::elf:
		return "ELF";
	case NormalBootSource::self:
		return "SELF";
	case NormalBootSource::iso:
		return "ISO9660";
	}
	return "ELF";
}

inline std::string format_normal_boot_source(const BootResult& result)
{
	std::ostringstream out;
	out << "source       : " << normal_boot_source_text(normal_boot_source(result)) << '\n';
	if (result.was_self)
	{
		out << "self         : revision 0x" << std::hex << std::nouppercase << std::setw(4)
		    << std::setfill('0') << result.self_revision << ", program type " << std::dec
		    << result.self_program_type << ", version 0x" << std::hex << std::nouppercase
		    << std::setw(16) << std::setfill('0') << result.self_program_version << '\n';
	}
	return out.str();
}

inline std::string format_normal_boot_failure(const BootResult& result)
{
	std::string out = "boot failed: ";
	out += result.error;
	out += '\n';
	return out;
}

inline std::string format_normal_boot_termination_and_exit(const BootResult& result)
{
	return format_termination(result) + (result.loaded ? "exit: 0\n" : "exit: 1\n");
}

inline std::uint64_t normal_boot_step_limit(std::uint64_t requested, bool debug_run,
                                            std::uint64_t run_frames)
{
	if (requested != 0)
	{
		return requested;
	}
	if (run_frames != 0)
	{
		return 1ull << 28;
	}
	if (debug_run)
	{
		return 1ull << 26;
	}
	return 1ull << 22;
}

}
