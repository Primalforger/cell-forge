#pragma once

#include "../debug/replay.h"
#include "../debug/trace.h"
#include "performance_stats.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cellforge {

class EmulatedDevices;

// Version string of the CellForge emulator core.
std::string_view version();

// Initialize logging sinks (console and rotating file under the working dir).
void init_logging();

struct DebugOptions
{
	std::vector<std::uint32_t> ppu_breakpoints;
	std::vector<std::uint32_t> spu_breakpoints;
	std::uint32_t watch_ea = 0;
	std::uint32_t watch_bytes = 0;
	bool dump_threads = false;
	debug::TraceConfig trace;
	debug::ReplayConfig replay;
};

// Result of booting an ELF image through the emulator.
struct BootResult
{
	bool ok = false;      // image loaded successfully
	bool loaded = false;  // segments mapped and entry set

	// Execution outcome (only meaningful when a CPU ran).
	bool halted = false;  // halted normally (SC / STOP / syscall / trap)
	bool illegal = false; // hit an unknown instruction or faulted
	bool fetch_fault = false; // `illegal` came from the fetch, not decode/dispatch
	std::uint32_t illegal_pc = 0; // fetch address when `illegal`
	std::uint32_t illegal_word = 0; // guest instruction word at `illegal_pc`
	std::uint64_t illegal_lr = 0;
	std::uint64_t illegal_ctr = 0;
	std::uint64_t illegal_sp = 0;
	std::string illegal_context;

	bool watch_present = false;
	std::uint32_t watch_ea = 0;
	std::uint32_t watch_initial_word = 0;
	std::uint32_t watch_final_word = 0;
	std::string watched_import;
	bool step_limit = false; // step budget exhausted
	bool stopped = false;    // host frame callback stopped the run cleanly
	bool deadlock = false;
	bool memory_fault = false;
	std::uint64_t steps = 0;
	std::uint32_t final_pc = 0; // PPU NIA of the active thread when the run stopped

	// Process lifetime (PPU images under the kernel).
	bool exited = false;          // process terminated via sys_process_exit
	std::int32_t exit_code = 0;   // sys_process_exit status when `exited`
	bool syscall_unhandled = false; // halted: syscall unknown or unimplemented

	// Image properties.
	std::uint32_t machine = 0; // 21 = PPU (PPC64), 23 = SPU
	std::uint64_t entry = 0;
	std::uint64_t loaded_segments = 0;
	std::uint64_t loaded_bytes = 0;
	std::uint64_t imports = 0; // import stubs declared by PT_PS3_PRX_PARAM
	std::uint64_t rsx_draw_calls = 0; // draw calls decoded from guest GCM submissions
	std::uint64_t rsx_vertex_bytes = 0;
	std::uint64_t rsx_index_values = 0;
	std::uint64_t rsx_flip_count = 0;
	std::uint64_t rsx_run_ns = 0;
	std::uint64_t rsx_command_trace_entries = 0;
	std::uint64_t rsx_command_trace_dropped = 0;
	std::string rsx_first_shader_capture_json;
	std::string rsx_first_cpu_frame_ppm;
	std::string rsx_stats_json;
	std::string rsx_command_trace_json;
	PerformanceStats performance;

		std::uint32_t sysutil_registered_callbacks = 0;
	std::uint64_t sysutil_callback_read_count = 0;
	std::size_t sysutil_pending_callbacks = 0;
	std::string ppu_state_dump;
	std::string spu_state_dump;
	std::string memory_dump;
	bool debug_breakpoint_hit = false;
	bool debug_breakpoint_is_spu = false;
	std::uint32_t debug_breakpoint_pc = 0;
	std::uint32_t debug_breakpoint_word = 0;
	std::size_t debug_breakpoint_thread = 0;
	bool debug_watchpoint_hit = false;
	std::uint32_t debug_watchpoint_ea = 0;
	std::uint32_t debug_watchpoint_before = 0;
	std::uint32_t debug_watchpoint_after = 0;
	std::uint32_t debug_watchpoint_pc = 0;
	std::size_t debug_watchpoint_thread = 0;
	std::string thread_dump;
	std::string debug_trace_json;
	debug::ReplaySession replay_session;
	bool replay_session_valid = false;
	std::string replay_mismatch;

	bool was_self = false;
     // input was a decrypted SELF image

	bool was_iso = false;      // input was an ISO containing PS3_GAME/USRDIR/EBOOT.BIN
	std::uint16_t self_revision = 0;
	std::uint32_t self_program_type = 0;
	std::uint64_t self_program_version = 0;

	// CPU-specific termination detail (PPU: r11 syscall id; SPU: stop signal).
	std::uint64_t cpu_signal = 0;

	// Guest-visible modules the boot exposes, so a caller can tell an
	// emulator with no devices from one whose registry was never built.
	// See src/emulator/devices.h.
	std::uint64_t device_modules = 0;

	// When execution stopped at a registered import stub whose module/fnid the
	// device registry does not implement, this is "<module>:0x<fnid>".
	std::string unresolved_import;

	std::string error;
};

std::string format_termination(const BootResult& r);

// Detect whether `elf` is a PPU or SPU image and boot it: load all PT_LOAD
// segments into the CPU's memory model (PPU main RAM / SPU local store), set
// the program counter / NIA to the entry point, and run until the CPU stops,
// faults, or `max_steps` instructions execute. Returns false in `ok` with
// `error` set when the image cannot be loaded at all.
//
// `devices` is optional. When supplied it is used as-is, so a caller can reach
// the module registry and the pad model after the boot; when null a local
// instance is created and discarded. Either way the registry is populated, so
// the guest-call entry point has somewhere to dispatch to (see
// src/emulator/devices.h). Note that this registry is reached by a far jump at a
// guest address; the MMIO window is a separate mechanism and no device is
// attached to it here.
BootResult boot_elf(const std::uint8_t* elf, std::size_t size,
                     std::uint64_t max_steps = 1ull << 22, EmulatedDevices* devices = nullptr,
                     std::size_t ppu_dump_instructions = 0,
                     std::size_t spu_dump_instructions = 0,
                      std::uint32_t memory_dump_ea = 0,
                      std::size_t memory_dump_bytes = 0,
                      const DebugOptions& debug = {});

// Boot a file path. ISO9660 images are searched for PS3_GAME/USRDIR/EBOOT.BIN;
// SELF images are decrypted to an ELF before loading. Plain ELF paths behave
// like boot_elf. `was_self` / `was_iso` in the result report which path was used.
BootResult boot_image(const std::string& path,
                       std::uint64_t max_steps = 1ull << 22, EmulatedDevices* devices = nullptr,
                       std::size_t ppu_dump_instructions = 0,
                       std::size_t spu_dump_instructions = 0,
                        std::uint32_t memory_dump_ea = 0,
                        std::size_t memory_dump_bytes = 0,
                        const DebugOptions& debug = {});

} // namespace cellforge
