#include "emulator.h"

#include "devices.h"

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "../loader/iso9660.h"
#include "../loader/self.h"
#include "../memory/memory_dump.h"
#include "../memory/memory_space.h"
#include "../memory/watchpoint.h"
#include "../kernel/kernel.h"
#include "../ppu/interpreter.h"
#include "../ppu/loader.h"
#include "../spu/disassembler.h"
#include "../spu/interpreter.h"
#include "../spu/loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <memory>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

namespace cellforge {

std::string_view version() {
    return CELLFORGE_VERSION;
}

void init_logging() {
    auto console = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto file = std::make_shared<spdlog::sinks::basic_file_sink_mt>("cellforge.log", true);
#ifdef _WIN32
    auto debug = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#endif

    std::vector<spdlog::sink_ptr> sinks{console, file};
#ifdef _WIN32
    sinks.push_back(debug);
#endif

    auto logger = std::make_shared<spdlog::logger>("cellforge", sinks.begin(), sinks.end());
    spdlog::set_default_logger(logger);
    spdlog::set_level(spdlog::level::info);
    spdlog::flush_on(spdlog::level::warn);
}

std::string format_termination(const BootResult& r)
{
    std::ostringstream out;
    const auto append_illegal_detail = [&] {
        out << "instruction  : 0x" << std::hex << std::setw(8) << std::setfill('0')
            << r.illegal_word << '\n';
        out << "lr           : 0x" << std::hex << std::setw(8) << std::setfill('0')
            << r.illegal_lr << '\n';
        out << "ctr          : 0x" << std::hex << std::setw(8) << std::setfill('0')
            << r.illegal_ctr << '\n';
        out << "sp           : 0x" << std::hex << std::setw(8) << std::setfill('0')
            << r.illegal_sp << '\n' << std::dec;
        if (!r.illegal_context.empty())
        {
            out << "context      :\n" << r.illegal_context;
        }
        if (!r.unresolved_import.empty())
        {
            out << "import       : unresolved " << r.unresolved_import << '\n';
        }
    };

    if (r.debug_breakpoint_hit || r.debug_watchpoint_hit)
    {
        out << "result       : debug stop\n";
    }
    else if (r.exited)
    {
        out << "result       : exited with code " << r.exit_code << '\n';
    }
    else if (!r.unresolved_import.empty())
    {
        out << "result       : unsupported import " << r.unresolved_import << '\n';
        append_illegal_detail();
    }
    else if (r.memory_fault)
    {
        out << "result       : memory fault at 0x" << std::hex << std::setw(8)
            << std::setfill('0') << r.illegal_pc << '\n' << std::dec;
        out << "fault        : " << (r.fetch_fault ? "fetch" : "data") << '\n';
        append_illegal_detail();
    }
    else if (r.illegal)
    {
        out << "result       : illegal instruction at 0x" << std::hex << std::setw(8)
            << std::setfill('0') << r.illegal_pc << '\n' << std::dec;
        out << "fault        : decode\n";
        append_illegal_detail();
    }
    else if (r.deadlock)
    {
        out << "result       : deadlock\n";
    }
    else if (r.stopped)
    {
        out << "result       : stopped by host loop\n";
    }
    else if (r.halted)
    {
        out << "result       : halted (syscall/signal " << r.cpu_signal << ")\n";
    }
    else if (r.step_limit)
    {
        if (r.machine == 21)
        {
            out << "result       : step limit reached at 0x" << std::hex << std::setw(8)
                << std::setfill('0') << r.final_pc << '\n' << std::dec;
        }
        else
        {
            out << "result       : step limit reached\n";
        }
    }
    return out.str();
}

namespace {

constexpr std::uint8_t el_ei_magic0 = 0x7f;
constexpr std::uint8_t el_ei_magic1 = 'E';
constexpr std::uint8_t el_ei_magic2 = 'L';
constexpr std::uint8_t el_ei_magic3 = 'F';
constexpr std::uint8_t el_elf_class64 = 2;
constexpr std::uint16_t el_em_ppc64 = 21;
constexpr std::uint16_t el_em_spu = 23;

BootResult probe_first(const std::uint8_t* elf, std::size_t size)
{
	BootResult r;
	if (elf == nullptr || size < 20)
	{
		r.error = "file too small to be an ELF image";
		return r;
	}
	if (elf[0] != el_ei_magic0 || elf[1] != el_ei_magic1 || elf[2] != el_ei_magic2 || elf[3] != el_ei_magic3)
	{
		r.error = "not an ELF image (bad magic)";
		return r;
	}
	const std::uint16_t machine = static_cast<std::uint16_t>((static_cast<std::uint16_t>(elf[18]) << 8) | elf[19]);
	r.machine = machine;
	return r;
}

bool read_whole_file(const std::string& path, std::vector<std::uint8_t>& data, std::string& error)
{
	std::ifstream file(path, std::ios::binary);
	if (!file)
	{
		error = "cannot open " + path;
		return false;
	}
	file.seekg(0, std::ios::end);
	const std::streamoff end = file.tellg();
	if (end < 0)
	{
		error = "cannot determine size of " + path;
		return false;
	}
	constexpr std::streamoff max_size = 512ll * 1024 * 1024;
	if (end > max_size)
	{
		error = "input is too large to load as a single image: " + path;
		return false;
	}
	file.seekg(0, std::ios::beg);
	data.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	if (!file && !file.eof())
	{
		error = "cannot read " + path;
		return false;
	}
	return true;
}

std::uint32_t read_le32(const std::uint8_t* p)
{
	return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
	       (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint16_t read_le16(const std::uint8_t* p)
{
	return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
	                                  (static_cast<std::uint16_t>(p[1]) << 8));
}

bool parse_psf_params(const std::vector<std::uint8_t>& data,
                      std::map<std::string, std::string>& params, std::string& title_id)
{
	if (data.size() < 20 || data[0] != 0 || data[1] != 'P' || data[2] != 'S' || data[3] != 'F')
	{
		return false;
	}
	const std::size_t key_table = read_le32(data.data() + 8);
	const std::size_t data_table = read_le32(data.data() + 12);
	const std::size_t count = read_le32(data.data() + 16);
	if (key_table > data.size() || data_table > data.size() ||
	    20 + count * 16 > data.size())
	{
		return false;
	}
	for (std::size_t i = 0; i < count; ++i)
	{
		const std::uint8_t* key = data.data() + 20 + i * 16;
		const std::size_t key_offset = read_le16(key);
		const std::size_t value_size = read_le32(key + 4);
		const std::size_t value_offset = read_le32(key + 12);
		if (key_table + key_offset >= data.size() ||
		    data_table + value_offset > data.size() ||
		    value_size > data.size() - (data_table + value_offset))
		{
			continue;
		}
		std::string name;
		for (std::size_t p = key_table + key_offset; p < data.size() && data[p] != 0; ++p)
		{
			name.push_back(static_cast<char>(data[p]));
		}
		if (std::getenv("CELLFORGE_TRACE_GAME") != nullptr)
		{
			std::fprintf(stderr, "psf key=%s keyoff=%zu len=%zu max=%u valueoff=%zu\n",
			             name.c_str(), key_offset, value_size, read_le32(key + 8),
			             data_table + value_offset);
		}
		std::string value(reinterpret_cast<const char*>(data.data() + data_table + value_offset),
		                  value_size);
		while (!value.empty() && value.back() == '\0')
		{
			value.pop_back();
		}
		params[name] = value;
		if (name != "TITLE_ID")
		{
			continue;
		}
		if (value.empty() || value.size() > 16)
		{
			continue;
		}
		bool valid = true;
		for (const char c : value)
		{
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-')
			{
				valid = false;
				break;
			}
		}
		if (valid)
		{
			title_id = value;
		}
	}
	return !title_id.empty();
}

bool seed_disc_storage(const std::shared_ptr<loader::IsoImage>& iso, kernel::StorageSeed& seed,
                       std::string& title_id, std::string& error)
{
	std::vector<loader::IsoListedEntry> entries;
	if (!iso->list_entries(entries, error))
	{
		return false;
	}
	seed.read_file = [iso](std::string_view path, std::vector<std::uint8_t>& out,
	                       std::string& read_error) {
		return iso->read_file(std::string(path), out, read_error);
	};
	for (const loader::IsoListedEntry& entry : entries)
	{
		seed.entries.push_back(kernel::StorageSeedEntry{"/dev_bdvd/" + entry.path, entry.path,
		                                                entry.size, entry.directory});
	}

	std::vector<std::uint8_t> param;
	std::string param_error;
	if (iso->read_file("PS3_GAME/PARAM.SFO", param, param_error))
	{
		parse_psf_params(param, seed.params, title_id);
	}

	if (!title_id.empty())
	{
		const std::string disc_user = "PS3_GAME/USRDIR";
		const std::string app_user = "/dev_hdd0/game/" + title_id + "/USRDIR";
		for (const loader::IsoListedEntry& entry : entries)
		{
			if (entry.path.compare(0, disc_user.size(), disc_user) != 0)
			{
				continue;
			}
			const std::string suffix = entry.path.substr(disc_user.size());
			if (!suffix.empty() && suffix.front() != '/')
			{
				continue;
			}
			seed.entries.push_back(kernel::StorageSeedEntry{app_user + suffix, entry.path,
			                                                entry.size, entry.directory});
		}
	}
	return true;
}

bool contains_address(const std::vector<std::uint32_t>& addresses, std::uint32_t value)
{
	return std::find(addresses.begin(), addresses.end(), value) != addresses.end();
}

void apply_debug_result(BootResult& r, const kernel::KernelRunResult& run)
{
	r.debug_breakpoint_hit = run.debug_breakpoint_hit;
	r.debug_breakpoint_is_spu = run.debug_breakpoint_is_spu;
	r.debug_breakpoint_pc = run.debug_breakpoint_pc;
	r.debug_breakpoint_word = run.debug_breakpoint_word;
	r.debug_breakpoint_thread = run.debug_breakpoint_thread;
	r.debug_watchpoint_hit = run.debug_watchpoint_hit;
	r.debug_watchpoint_ea = run.debug_watchpoint_ea;
	r.debug_watchpoint_before = run.debug_watchpoint_before;
	r.debug_watchpoint_after = run.debug_watchpoint_after;
	r.debug_watchpoint_pc = run.debug_watchpoint_pc;
	r.debug_watchpoint_thread = run.debug_watchpoint_thread;
}

std::uint64_t replay_clock_sec = 0;
std::uint64_t replay_clock_nsec = 0;

void replay_clock_now(std::uint64_t& sec, std::uint64_t& nsec)
{
	sec = replay_clock_sec;
	nsec = replay_clock_nsec;
}

std::uint64_t hash_image(const std::uint8_t* data, std::size_t size)
{
	if (size == 0)
	{
		return debug::replay_hash({});
	}
	return debug::replay_hash(std::string_view(reinterpret_cast<const char*>(data), size));
}

std::uint64_t hash_storage_seed(const kernel::StorageSeed& seed)
{
	std::ostringstream out;
	for (const kernel::StorageSeedEntry& entry : seed.entries)
	{
		out << "e:" << entry.path << '\0' << entry.source_path << '\0' << entry.size << ':'
		    << (entry.directory ? 1 : 0) << '\n';
	}
	for (const kernel::StorageSeedFile& file : seed.files)
	{
		out << "f:" << file.path << '\0' << hash_image(file.data.data(), file.data.size()) << ':'
		    << file.data.size() << '\n';
	}
	for (const auto& param : seed.params)
	{
		out << "p:" << param.first << '\0' << param.second << '\n';
	}
	return debug::replay_hash(out.str());
}

void finalize_replay_session(BootResult& r, const DebugOptions& debug,
                             const EmulatedDevices& devices, const std::uint8_t* elf,
                             std::size_t size, std::uint64_t max_steps,
                             const std::string& trace_json, const std::string& thread_dump)
{
	if (debug.replay.mode == debug::ReplayMode::Off)
	{
		return;
	}
	debug::ReplaySession session = debug.replay.session;
	session.schema = debug::kReplaySchema;
	if (session.id.empty())
	{
		session.id = "manual";
	}
	session.image_hash = hash_image(elf, size);
	session.title_id = devices.title_id();
	session.storage_hash = hash_storage_seed(devices.storage_seed());
	session.max_steps = max_steps;
	session.step_time_ns = debug.replay.session.step_time_ns != 0
	                           ? debug.replay.session.step_time_ns
	                           : 1;
	session.trace_entries = debug.replay.session.trace_entries != 0
	                            ? debug.replay.session.trace_entries
	                            : debug::kDefaultTraceEntries;
	session.inputs = debug.replay.recording != nullptr ? *debug.replay.recording
	                                                 : debug.replay.session.inputs;
	session.engine_version = std::string(version());
	session.backend = "cpu-interpreter";
	if (!session.title_id.empty())
	{
		session.workload_id = session.title_id;
	}
	else
	{
		std::ostringstream workload;
		workload << session.image_kind << ':' << debug::hex_u64(session.image_hash) << ':'
		         << debug::hex_u64(session.storage_hash);
		session.workload_id = workload.str();
	}

	debug::ReplaySummary summary;
	summary.steps = r.steps;
	summary.final_pc = r.final_pc;
	summary.exit_code = r.exit_code;
	summary.halted = r.halted;
	summary.exited = r.exited;
	summary.step_limit = r.step_limit;
	summary.stopped = r.stopped;
	summary.illegal = r.illegal;
	summary.rsx_flip_count = r.rsx_flip_count;
	std::ostringstream digest_input;
	digest_input << trace_json << '\n' << thread_dump;
	summary.trace_digest = debug::replay_hash(digest_input.str());
	summary.digest = debug::replay_summary_digest(summary);
	if (debug.replay.mode == debug::ReplayMode::Playback)
	{
		session.baseline = session.expected;
	}
	session.expected = summary;

	r.replay_session = std::move(session);
	r.replay_session_valid = true;
	if (debug.replay.mode == debug::ReplayMode::Playback)
	{
		r.replay_mismatch = debug::replay_mismatch(debug.replay.session, r.replay_session);
		if (!r.replay_mismatch.empty())
		{
			r.replay_session.mismatch = r.replay_mismatch;
			r.replay_session.ppu_state = r.ppu_state_dump;
			r.replay_session.spu_state = r.spu_state_dump;
			r.replay_session.memory_snapshot = r.memory_dump;
			r.replay_session.thread_state = thread_dump;
			r.replay_session.illegal_context = r.illegal_context;
			r.replay_session.unresolved_import = r.unresolved_import;
		}
	}
}

spu::SpuRunResult run_spu_with_debug(spu::SpuState& state, std::uint64_t max_steps,
                                      const DebugOptions& debug,
                                      ::cellforge::debug::TraceRecorder& trace, BootResult& r)
{
	std::array<std::uint8_t, memory::kMaxWatchBytes> watch_before{};
	bool watch_active = false;
	if (state.memory != nullptr)
	{
		watch_active = memory::capture_watch(*state.memory, debug.watch_ea, debug.watch_bytes,
		                                     watch_before);
	}
	if (debug.spu_breakpoints.empty() && !watch_active)
	{
		return spu::spu_run(state, max_steps, &trace, 0);
	}
	spu::SpuRunResult total;
	if (state.stop_requested || state.halted)
	{
		return spu::spu_run(state, 0, &trace, 0);
	}
	spu::spu_try_start(state);
	for (;;)
	{
		if (total.steps >= max_steps)
		{
			total.step_limit = true;
			break;
		}
		if (state.channel_waiting())
		{
			total.channel_wait = true;
			break;
		}
		if (!debug.spu_breakpoints.empty() && contains_address(debug.spu_breakpoints, state.pc))
		{
			r.debug_breakpoint_hit = true;
			r.debug_breakpoint_is_spu = true;
			r.debug_breakpoint_pc = state.pc;
			r.debug_breakpoint_word = state.ls.read_word(state.pc);
			break;
		}
		const std::uint32_t step_pc = state.pc;
		if (!spu::spu_step(state, &trace, 0))
		{
			continue;
		}
		++total.steps;
		if (watch_active && memory::watchpoint_changed(*state.memory, debug.watch_ea,
		                                               debug.watch_bytes, watch_before))
		{
			std::array<std::uint8_t, memory::kMaxWatchBytes> watch_after{};
			memory::capture_watch(*state.memory, debug.watch_ea, debug.watch_bytes, watch_after);
			r.debug_watchpoint_hit = true;
			r.debug_watchpoint_ea = debug.watch_ea;
			r.debug_watchpoint_before = memory::watch_word(watch_before);
			r.debug_watchpoint_after = memory::watch_word(watch_after);
			r.debug_watchpoint_pc = step_pc;
			break;
		}
		if (state.halted || state.illegal)
		{
			spu::SpuRunResult final = spu::spu_run(state, 0, &trace, 0);
			final.steps = total.steps;
			return final;
		}
	}
	total.illegal = state.illegal;
	total.illegal_pc = state.illegal_pc;
	total.signal = state.signal_code;
	return total;
}

BootResult boot_decrypted_self(const loader::SelfDecryptResult& decrypted,
                                std::uint64_t max_steps, EmulatedDevices* devices,
                                std::size_t ppu_dump_instructions,
                                std::size_t spu_dump_instructions,
                                 std::uint32_t memory_dump_ea,
                                 std::size_t memory_dump_bytes,
                                 const DebugOptions& debug)
{
	BootResult result;
	result.was_self = true;
	result.self_revision = decrypted.revision;
	result.self_program_type = decrypted.program_type;
	result.self_program_version = decrypted.program_version;
	if (!decrypted.ok)
	{
		result.error = decrypted.error;
		return result;
	}
	if (const char* dump_path = std::getenv("CELLFORGE_DUMP_ELF");
	    dump_path != nullptr && dump_path[0] != '\0')
	{
		std::ofstream out(dump_path, std::ios::binary);
		out.write(reinterpret_cast<const char*>(decrypted.elf.data()),
		          static_cast<std::streamsize>(decrypted.elf.size()));
	}
	BootResult booted = boot_elf(decrypted.elf.data(), decrypted.elf.size(), max_steps, devices,
	                             ppu_dump_instructions, spu_dump_instructions, memory_dump_ea,
	                             memory_dump_bytes, debug);
	booted.was_self = true;
	booted.self_revision = result.self_revision;
	booted.self_program_type = result.self_program_type;
	booted.self_program_version = result.self_program_version;
	if (booted.replay_session_valid)
	{
		booted.replay_session.image_kind = "self";
	}
	return booted;
}

} // namespace

BootResult boot_elf(const std::uint8_t* elf, std::size_t size, std::uint64_t max_steps,
                     EmulatedDevices* devices, std::size_t ppu_dump_instructions,
                      std::size_t spu_dump_instructions, std::uint32_t memory_dump_ea,
                      std::size_t memory_dump_bytes, const DebugOptions& debug)
{
	BootResult r = probe_first(elf, size);
	if (!r.error.empty())
	{
		return r;
	}
	const bool replay_active = debug.replay.mode != debug::ReplayMode::Off;
	const std::uint64_t image_hash = hash_image(elf, size);

	// The registry is populated even for a run that never calls a module, so
	// that a caller holding this instance sees the same set of modules
	// regardless of how far the image got.
	EmulatedDevices local_devices;
	EmulatedDevices& devs = devices != nullptr ? *devices : local_devices;
	r.device_modules = devs.module_count();

	const bool is_ppu = (r.machine == el_em_ppc64) && (elf[4] == el_elf_class64);
	const bool is_spu = (r.machine == el_em_spu) && (elf[4] != el_elf_class64);

	if (is_ppu)
	{
		memory::MemorySpace mem;
		ppu::PpuState state{mem};
		// Attach before loading, so a call into an export stub is intercepted from
		// the first instruction onwards rather than only once the entry point has
		// been reached.
		devs.attach_to(state);
		const ppu::PpuLoadResult load = ppu::ppu_load_elf(state, elf, size);
		if (!load.ok)
		{
			r.ok = false;
			r.loaded = false;
			r.error = load.error;
			return r;
		}
		r.loaded = true;
		r.entry = load.entry;
		r.loaded_segments = load.loaded_segments;
		r.loaded_bytes = load.loaded_bytes;
		r.imports = load.imports.size();

		if (const char* watch_text = std::getenv("CELLFORGE_WATCH_EA");
		    watch_text != nullptr && watch_text[0] != '\0')
		{
			char* end = nullptr;
			const unsigned long parsed = std::strtoul(watch_text, &end, 0);
			if (end != watch_text &&
			    static_cast<std::uint32_t>(parsed) < memory::MemorySpace::kRamSize &&
			    mem.valid(static_cast<std::uint32_t>(parsed), 4))
			{
				r.watch_present = true;
				r.watch_ea = static_cast<std::uint32_t>(parsed);
				mem.read_u32(r.watch_ea, r.watch_initial_word);
			}
		}

		if (const char* import_text = std::getenv("CELLFORGE_IMPORT_AT");
		    import_text != nullptr && import_text[0] != '\0')
		{
			char* end = nullptr;
			const unsigned long parsed = std::strtoul(import_text, &end, 0);
			const std::uint32_t stub = static_cast<std::uint32_t>(parsed);
			if (end != import_text)
			{
				for (const ppu::PpuImport& import : load.imports)
				{
					if (import.stub != stub)
					{
						continue;
					}
					std::ostringstream name;
					name << import.library << ":0x" << std::hex << std::setw(8)
					     << std::setfill('0') << import.fnid;
					r.watched_import = name.str();
					break;
				}
			}
		}

		if (const char* dump_imports = std::getenv("CELLFORGE_DUMP_IMPORTS");
		    dump_imports != nullptr && dump_imports[0] != '\0')
		{
			for (const ppu::PpuImport& import : load.imports)
			{
				std::fprintf(stderr, "import %s:0x%08x stub=0x%08x\n",
				             import.library.c_str(), import.fnid, import.stub);
			}
		}

		// PS3 process-entry ABI: r3=argc, r4=argv, r5=envp, r6=envc,
		// r7=thread id, r8..r10=TLS, r11=e_entry, r12=malloc page size.
		// The CRT stores r12 into its malloc page-size global before libc starts;
		// leaving it zero makes dlmalloc divide by zero. r8..r10 are the PT_TLS
		// image address/size/mem-size handed to sys_initialize_tls: without them
		// the thread's static TLS window is all zeroes, so a title whose .tdata
		// seeds its current allocator pool (-1 = default heap) instead indexes
		// pool 0, which it never created.
		state.gpr[3] = 0;
		state.gpr[4] = 0;
		state.gpr[5] = 0;
		state.gpr[6] = 0;
		state.gpr[7] = 0;
		state.gpr[8] = load.tls.present ? load.tls.vaddr : 0;
		state.gpr[9] = load.tls.present ? load.tls.size : 0;
		state.gpr[10] = load.tls.present ? load.tls.mem_size : 0;
		state.gpr[11] = load.entry;
		state.gpr[12] = 0x100000;

		// A PS3 loader patches each `.sceStub.text` entry with the resolved
		// function descriptor. CellForge has no PRX resolver, so it intercepts
		// the stub address instead and reports an import the registry does not
		// define rather than letting the unpatched stub branch to garbage.
		for (const ppu::PpuImport& import : load.imports)
		{
			devs.far_jumps().add_import_stub(import.stub, import.library, import.fnid);
		}

		// PPU images are booted under the LV2 kernel service layer: SC is
		// dispatched (sys_process_exit terminates the process cleanly with its
		// exit code) and the thread resumes after serviced syscalls.
		kernel::PpuKernel kern;
		// Keep the heap out of the loaded image. The user heap starts at
		// 0x00200000, but a title's text/rodata can extend well past that
		// (JoJo's text runs to ~0x00ecb028), so an early TLS allocation would
		// otherwise zero live guest code.
		for (const ppu::PpuSegmentInfo& segment : load.segments)
		{
			if (segment.memsz != 0)
			{
				kern.reserve_user_memory_range(static_cast<std::uint32_t>(segment.vaddr), segment.memsz);
			}
		}
		kern.set_host_tick(devs.host_tick());
		// Advance the guest clock with retired instructions. Without this the
		// virtual clock only moves when every thread is blocked, which never
		// happens on a title whose worker threads busy-wait on an usleep loop.
		kern.set_step_time(replay_active && debug.replay.session.step_time_ns != 0
		                       ? debug.replay.session.step_time_ns
		                       : 1);
		if (replay_active)
		{
			replay_clock_sec = debug.replay.session.clock_sec;
			replay_clock_nsec = debug.replay.session.clock_nsec;
			kern.set_clock(replay_clock_now);
		}
		if (devs.frame_callback())
			kern.set_frame_callback(devs.frame_callback());
		kern.set_storage_seed(devs.storage_seed());
		if (!devs.title_id().empty() && !kern.configure_title_storage(devs.title_id()))
		{
			kern.set_title_id(devs.title_id());
		}
		kernel::KernelDebugOptions kernel_debug;
		kernel_debug.ppu_breakpoints = debug.ppu_breakpoints;
		kernel_debug.spu_breakpoints = debug.spu_breakpoints;
		kernel_debug.watch_ea = debug.watch_ea;
		kernel_debug.watch_bytes = debug.watch_bytes;
		kernel_debug.trace = debug.trace;
		if (replay_active)
		{
			kernel_debug.trace.ppu = true;
			kernel_debug.trace.spu = true;
			kernel_debug.trace.dma = true;
			kernel_debug.trace.mailbox = true;
			kernel_debug.trace.syscall = true;
			kernel_debug.trace.entries = debug.replay.session.trace_entries != 0
			                                 ? debug.replay.session.trace_entries
			                                 : debug::kDefaultTraceEntries;
		}
		kern.set_debug_options(kernel_debug);
		const kernel::KernelRunResult run = kern.run(state, max_steps);
		apply_debug_result(r, run);
		if (debug.dump_threads)
		{
			r.thread_dump = kern.thread_dump();
		}
		if ((run.deadlock || run.step_limit) &&
		    (std::getenv("CELLFORGE_DUMP_DEADLOCK") != nullptr ||
		     std::getenv("CELLFORGE_DUMP_STATE") != nullptr))
		{
			std::fprintf(stderr, "%s", kern.thread_state_summary().c_str());
		}
		if (r.watch_present)
		{
			mem.read_u32(r.watch_ea, r.watch_final_word);
		}
		r.halted = run.halted || run.exited || run.unhandled_syscall;
		r.illegal = run.illegal;
		r.fetch_fault = run.fetch_fault;
		r.illegal_pc = run.illegal_pc;
		r.illegal_word = run.illegal_word;
		r.illegal_lr = run.illegal_lr;
		r.illegal_ctr = run.illegal_ctr;
		r.illegal_sp = run.illegal_sp;
		r.step_limit = run.step_limit;
		r.stopped = run.stopped;
		r.deadlock = run.deadlock;
		r.memory_fault = run.memory_fault;
		r.steps = run.steps;
		r.final_pc = run.final_pc;
		r.rsx_draw_calls = kern.cell_gcm_draw_calls();
		r.rsx_vertex_bytes = kern.cell_gcm_vertex_bytes();
		r.rsx_index_values = kern.cell_gcm_index_values();
		r.rsx_flip_count = kern.cell_gcm_flip_count();
		r.rsx_run_ns = kern.cell_gcm_run_ns();
		r.rsx_command_trace_entries = kern.cell_gcm_command_trace_entries();
		r.rsx_command_trace_dropped = kern.cell_gcm_command_trace_dropped();
		r.rsx_first_shader_capture_json = kern.cell_gcm_first_shader_capture();
		r.rsx_first_cpu_frame_ppm = kern.cell_gcm_first_cpu_frame_ppm();
		r.rsx_stats_json = kern.cell_gcm_stats_json();
		r.rsx_command_trace_json = kern.cell_gcm_command_trace_json();
		const kernel::KernelPerformanceCounters& kp = kern.performance_counters();
		r.performance.ppu_steps = kp.ppu_steps;
		r.performance.spu_steps = kp.spu_steps;
		r.performance.callback_steps = kp.callback_steps;
		r.performance.guest_time_ns = kp.guest_time_ns;
		r.performance.workload_latency_ns = kp.guest_time_ns;
		r.performance.spu_dma_get_bytes = kp.spu_dma_get_bytes;
		r.performance.spu_dma_put_bytes = kp.spu_dma_put_bytes;
		r.performance.spu_dma_zero_bytes = kp.spu_dma_zero_bytes;
		r.performance.spu_dma_transfers = kp.spu_dma_transfers;
		r.performance.spu_dma_faults = kp.spu_dma_faults;
		r.performance.memory_proxy_bytes = kp.spu_dma_get_bytes + kp.spu_dma_put_bytes +
		                                   kp.spu_dma_zero_bytes + r.rsx_vertex_bytes;
		r.performance.sync_blocks = kp.sync_blocks;
		r.performance.sync_yields = kp.sync_yields;
		r.performance.sync_wakes = kp.sync_wakes;
		r.performance.sync_sleep_wakes = kp.sync_sleep_wakes;
		r.performance.ppu_slices = kp.ppu_slices;
		r.performance.spu_slices = kp.spu_slices;
		r.performance.frame_flips = r.rsx_flip_count;
		r.performance.frame_run_ns = r.rsx_run_ns;
		r.performance.frame_max_gap_ns = kern.cell_gcm_max_frame_gap_ns();
		r.performance.frame_average_gap_ns = kern.cell_gcm_average_frame_gap_ns();
		std::string replay_trace_json;
		std::string replay_thread_dump;
		if (replay_active)
		{
			replay_trace_json = kern.debug_trace().to_json();
			replay_thread_dump = kern.thread_dump();
		}
		if (debug.trace.any())
		{
			r.debug_trace_json = replay_active
			                         ? replay_trace_json
			                         : kern.debug_trace().to_json(
			                               debug.trace.rsx ? r.rsx_command_trace_json
			                                               : std::string{});
		}
		for (std::uint32_t slot = 0; slot < 4; ++slot)
		{
			if (kern.sysutil_callback(slot) != 0)
				++r.sysutil_registered_callbacks;
		}
		r.sysutil_callback_read_count = kern.sysutil_callback_read_count();
		r.sysutil_pending_callbacks = kern.sysutil_pending_callback_count();
		const std::size_t ppu_state_instructions = ppu_dump_instructions != 0
		                                              ? ppu_dump_instructions
		                                              : debug::kReplayStateInstructions;
		const std::size_t spu_state_instructions = spu_dump_instructions != 0
		                                              ? spu_dump_instructions
		                                              : debug::kReplayStateInstructions;
		const std::uint32_t replay_memory_ea = r.final_pc >= 256 ? (r.final_pc - 256) & ~0xffu : 0;
		const std::uint32_t memory_ea = memory_dump_bytes != 0 ? memory_dump_ea : replay_memory_ea;
		const std::size_t memory_bytes =
		    memory_dump_bytes != 0 ? memory_dump_bytes : debug::kReplayMemoryBytes;
		if (replay_active || ppu_dump_instructions != 0)
		{
			r.ppu_state_dump = kern.ppu_state_dump(ppu_state_instructions);
		}
		if (replay_active || spu_dump_instructions != 0)
		{
			r.spu_state_dump = kern.spu_state_dump(spu_state_instructions);
		}
		if (replay_active || memory_dump_bytes != 0)
		{
			const std::uint32_t dump_bytes = memory_bytes > 0xffffffffull
			                                     ? 0xffffffffu
			                                     : static_cast<std::uint32_t>(memory_bytes);
			r.memory_dump = memory::memory_dump(mem, memory_ea, dump_bytes);
		}
		r.exited = run.exited;
		r.exit_code = run.exit_code;
		r.syscall_unhandled = run.unhandled_syscall;
		r.cpu_signal = run.syscall_id;
		if (run.illegal)
		{
			std::ostringstream context;
			auto append_context = [&](const char* label, std::uint64_t address) {
				const std::uint32_t ea = static_cast<std::uint32_t>(address);
				const std::uint32_t start = ea >= 16 ? (ea - 16) & ~0xfu : 0;
				context << label << ":\n";
				for (std::uint32_t addr = start; addr < start + 64; addr += 4)
				{
					std::uint32_t word = 0;
					const bool valid = mem.valid(addr, 4);
					if (valid)
					{
						mem.read_u32(addr, word);
					}
					context << std::hex << std::setw(8) << std::setfill('0') << addr << ": ";
					if (valid)
					{
						context << std::setw(8) << word;
					}
					else
					{
						context << "????????";
					}
					if ((addr & 0xfu) == 0xcu)
					{
						context << '\n';
					}
					else
					{
						context << ' ';
					}
				}
			};
			append_context("pc context", run.illegal_pc);
			append_context("lr context", run.illegal_lr);
			append_context("ctr context", run.illegal_ctr);
			context << "gprs:\n";
			for (int i = 0; i < 32; ++i)
			{
				context << 'r' << std::dec << i << ":0x" << std::hex << std::setw(16)
				        << std::setfill('0') << state.gpr[i];
				context << ((i % 4 == 3) ? '\n' : ' ');
			}
			context << "segments:\n";
			for (const ppu::PpuSegmentInfo& segment : load.segments)
			{
				context << std::hex << std::setw(8) << std::setfill('0') << segment.vaddr << "-"
				        << std::setw(8) << segment.vaddr + segment.filesz << " filesz="
				        << std::setw(8) << segment.filesz << " memsz=" << std::setw(8)
				        << segment.memsz << (segment.executable ? " x\n" : "\n");
			}
			r.illegal_context = context.str();

			if (const ppu::FarJump* jump = devs.far_jumps().find(run.illegal_pc))
			{
				std::ostringstream name;
				name << jump->module_name << ":0x" << std::hex << std::setw(8)
				     << std::setfill('0') << jump->fnid;
				r.unresolved_import = name.str();
			}
		}
		finalize_replay_session(r, debug, devs, elf, size, max_steps, replay_trace_json,
		                        replay_thread_dump);
		devs.set_storage_seed(kern.storage_snapshot());
		r.ok = true;
		return r;
	}

	if (is_spu)
	{
		debug::TraceConfig spu_trace_config = debug.trace;
		if (replay_active)
		{
			spu_trace_config.spu = true;
			spu_trace_config.dma = true;
			spu_trace_config.mailbox = true;
			spu_trace_config.entries = debug.replay.session.trace_entries != 0
			                               ? debug.replay.session.trace_entries
			                               : debug::kDefaultTraceEntries;
		}
		::cellforge::debug::TraceRecorder trace(spu_trace_config);
		memory::MemorySpace mem;
		spu::SpuState state;
		state.attach_memory(&mem);
		const spu::SpuLoadResult load = spu::spu_load_elf(state, elf, size);
		if (!load.ok)
		{
			r.ok = false;
			r.loaded = false;
			r.error = load.error;
			return r;
		}
		r.loaded = true;
		r.entry = load.entry;
		r.loaded_segments = load.loaded_segments;
		r.loaded_bytes = load.loaded_bytes;

		state.trace = &trace;
		state.trace_slot = 0;
		const spu::SpuRunResult run = run_spu_with_debug(state, max_steps, debug, trace, r);
		std::string replay_trace_json;
		std::string replay_thread_dump;
		if (replay_active)
		{
			replay_trace_json = trace.to_json();
		}
		if (debug.trace.any())
		{
			r.debug_trace_json = replay_active ? replay_trace_json : trace.to_json();
		}
		r.halted = run.halted;
		r.illegal = run.illegal;
		r.memory_fault = run.memory_fault;
		r.step_limit = run.step_limit;
		r.steps = run.steps;
		r.cpu_signal = run.signal;
		if (debug.dump_threads || replay_active)
		{
			std::ostringstream dump;
			dump << "threads: total=0 ready=0 current=0\n"
			     << "spus: total=1 live=1\n"
			     << "spu 0: id=0 alive=1 isolated=0 pc=0x" << std::hex << std::setw(8)
			     << std::setfill('0') << state.pc << " halted=" << std::dec
			     << (state.halted ? 1 : 0) << " signal=" << state.signal_code << '\n';
			if (replay_active)
			{
				replay_thread_dump = dump.str();
			}
			if (debug.dump_threads)
			{
				r.thread_dump = dump.str();
			}
		}
		const std::size_t spu_state_instructions = spu_dump_instructions != 0
		                                              ? spu_dump_instructions
		                                              : debug::kReplayStateInstructions;
		const std::uint32_t local_ea =
		    memory::kRawSpuBase + (state.pc & (memory::kSpuLsSize - 1));
		const std::uint32_t replay_memory_ea = local_ea >= 256 ? (local_ea - 256) & ~0xffu : 0;
		const std::uint32_t memory_ea = memory_dump_bytes != 0 ? memory_dump_ea : replay_memory_ea;
		const std::size_t memory_bytes =
		    memory_dump_bytes != 0 ? memory_dump_bytes : debug::kReplayMemoryBytes;
		if (replay_active || spu_dump_instructions != 0)
		{
			std::ostringstream dump;
			dump << "spu thread: direct image\n";
			dump << spu::spu_state_dump(state, spu_state_instructions);
			r.spu_state_dump = dump.str();
		}
		if (replay_active || memory_dump_bytes != 0)
		{
			const std::uint32_t dump_bytes = memory_bytes > 0xffffffffull
			                                     ? 0xffffffffu
			                                     : static_cast<std::uint32_t>(memory_bytes);
			r.memory_dump = memory::memory_dump(mem, memory_ea, dump_bytes);
		}
		finalize_replay_session(r, debug, devs, elf, size, max_steps, replay_trace_json,
		                        replay_thread_dump);
		r.ok = true;
		return r;
	}

	r.error = "unsupported ELF (expected EM_PPC64/64-bit or EM_SPU/32-bit)";
	return r;
}

BootResult boot_image(const std::string& path, std::uint64_t max_steps,
                       EmulatedDevices* devices, std::size_t ppu_dump_instructions,
                        std::size_t spu_dump_instructions, std::uint32_t memory_dump_ea,
                        std::size_t memory_dump_bytes, const DebugOptions& debug)
{
	auto iso = std::make_shared<loader::IsoImage>();
	std::string error;
	if (iso->open(path, error))
	{
		std::vector<std::uint8_t> eboot;
		BootResult result;
		result.was_iso = true;
		if (!iso->read_file("PS3_GAME/USRDIR/EBOOT.BIN", eboot, error))
		{
			result.error = "ISO: " + error;
			return result;
		}
		if (!loader::is_self_image(eboot.data(), eboot.size()))
		{
			result.error = "ISO: PS3_GAME/USRDIR/EBOOT.BIN is not a SELF image";
			return result;
		}
		EmulatedDevices local_devices;
		EmulatedDevices& devs = devices != nullptr ? *devices : local_devices;
		kernel::StorageSeed seed;
		std::string title_id;
		if (!seed_disc_storage(iso, seed, title_id, error))
		{
			result.error = "ISO: " + error;
			return result;
		}
		devs.set_storage_seed(std::move(seed));
		if (!title_id.empty())
		{
			devs.set_title_id(std::move(title_id));
		}
		const loader::SelfDecryptResult decrypted =
			loader::decrypt_self(eboot.data(), eboot.size());
		result = boot_decrypted_self(decrypted, max_steps, &devs, ppu_dump_instructions,
		                             spu_dump_instructions, memory_dump_ea, memory_dump_bytes,
		                             debug);
		result.was_iso = true;
		if (result.replay_session_valid)
		{
			result.replay_session.image_kind = "iso";
		}
		return result;
	}

	std::vector<std::uint8_t> data;
	if (!read_whole_file(path, data, error))
	{
		BootResult result;
		result.error = std::move(error);
		return result;
	}
	if (data.empty())
	{
		BootResult result;
		result.error = "input file is empty: " + path;
		return result;
	}
	if (loader::is_self_image(data.data(), data.size()))
	{
		const loader::SelfDecryptResult decrypted =
			loader::decrypt_self(data.data(), data.size());
		return boot_decrypted_self(decrypted, max_steps, devices, ppu_dump_instructions,
		                           spu_dump_instructions, memory_dump_ea, memory_dump_bytes, debug);
	}

	return boot_elf(data.data(), data.size(), max_steps, devices, ppu_dump_instructions,
	                spu_dump_instructions, memory_dump_ea, memory_dump_bytes, debug);
}

} // namespace cellforge
