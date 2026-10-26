#include "emulator.h"

#include "devices.h"

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "../memory/memory_space.h"
#include "../kernel/kernel.h"
#include "../ppu/interpreter.h"
#include "../ppu/loader.h"
#include "../spu/interpreter.h"
#include "../spu/loader.h"

#include <iomanip>
#include <memory>
#include <sstream>
#include <string_view>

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

} // namespace

BootResult boot_elf(const std::uint8_t* elf, std::size_t size, std::uint64_t max_steps,
                    EmulatedDevices* devices)
{
	BootResult r = probe_first(elf, size);
	if (!r.error.empty())
	{
		return r;
	}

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
		const kernel::KernelRunResult run = kern.run(state, max_steps);
		r.halted = run.halted || run.exited || run.unhandled_syscall;
		r.illegal = run.illegal;
		r.illegal_pc = run.illegal_pc;
		r.step_limit = run.step_limit;
		r.steps = run.steps;
		r.exited = run.exited;
		r.exit_code = run.exit_code;
		r.syscall_unhandled = run.unhandled_syscall;
		r.cpu_signal = run.syscall_id;
		if (run.illegal)
		{
			if (const ppu::FarJump* jump = devs.far_jumps().find(run.illegal_pc))
			{
				std::ostringstream name;
				name << jump->module_name << ":0x" << std::hex << std::setw(8)
				     << std::setfill('0') << jump->fnid;
				r.unresolved_import = name.str();
			}
		}
		r.ok = true;
		return r;
	}

	if (is_spu)
	{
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

		const spu::SpuRunResult run = spu::spu_run(state, max_steps);
		r.halted = run.halted;
		r.illegal = run.illegal;
		r.step_limit = run.step_limit;
		r.steps = run.steps;
		r.cpu_signal = run.signal;
		r.ok = true;
		return r;
	}

	r.error = "unsupported ELF (expected EM_PPC64/64-bit or EM_SPU/32-bit)";
	return r;
}

} // namespace cellforge