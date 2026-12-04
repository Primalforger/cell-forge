#include "kernel.h"

#include "../rsx/draw_consumer.h"
#include "../rsx/guest_memory_bridge.h"

#include "../device/fnid.h"
#include "../device/guest_memory.h"
#include "../memory/memory_space.h"
#include "../memory/watchpoint.h"
#include "../ppu/disassembler.h"
#include "../ppu/far_jump.h"
#include "../ppu/interpreter.h"
#include "../spu/disassembler.h"
#include "../spu/interpreter.h"
#include "../spu/loader.h"
#include "../ppu/loader.h"
#include "../ppu/state.h"
#include "../spu/mmio.h"
#include "../spu/state.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

namespace cellforge::kernel {

// A raw SPU's id is its MMIO slot, so the two caps have to agree. They are
// declared in two files (kRawSpuSlotCount here, MemorySpace::kMmioSlots in
// memory_space.h) and nothing else relates them, so 5 <= 8 holding today is a
// coincidence rather than an invariant. attach_mmio drops an out-of-range slot
// silently, so without this a slot count above the MMIO cap would compile, pass
// every test, and hand the guest an id with nothing behind it.
static_assert(kRawSpuSlotCount <= memory::MemorySpace::kMmioSlots,
              "every raw spu slot must be an MMIO slot the guest can reach");

// Defined with the fs helpers below; forward-declared here so the early
// exitspawn family (_sys_process_exit2, which sits with process dispatch) can
// reuse the same capped guest-string read.
static bool read_guest_cstr(ppu::PpuState& s, u32 addr, std::string& out,
                            bool allow_empty = false);

namespace {

char ascii_lower(char c)
{
	return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool sysutil_send_failed(u32 result)
{
	return result == kCellSysutilErrorValue || result == kCellSysutilErrorBusy;
}

bool has_sysutil_callback(const u32 callbacks[4])
{
	return callbacks[0] != 0 || callbacks[1] != 0 || callbacks[2] != 0 || callbacks[3] != 0;
}

bool path_equal_ci(std::string_view a, std::string_view b)
{
	if (a.size() != b.size())
	{
		return false;
	}
	for (std::size_t i = 0; i < a.size(); ++i)
	{
		if (ascii_lower(a[i]) != ascii_lower(b[i]))
		{
			return false;
		}
	}
	return true;
}

bool path_starts_with_ci(std::string_view path, std::string_view prefix)
{
	if (path.size() < prefix.size())
	{
		return false;
	}
	return path_equal_ci(path.substr(0, prefix.size()), prefix);
}

void trace_syscall(const ppu::PpuState& s, const SyscallEntry& e)
{
	static const bool enabled = []() {
		const char* value = std::getenv("CELLFORGE_TRACE_SYSCALLS");
		return value != nullptr && value[0] != '\0';
	}();
	if (!enabled || std::strncmp(e.name.data(), "sys_fs_", 7) != 0)
	{
		return;
	}
	static std::size_t count = 0;
	if (++count > 5000)
	{
		return;
	}
	std::fprintf(stderr,
	             "syscall %s pc=0x%08x r3=0x%llx r4=0x%llx r5=0x%llx r6=0x%llx\n",
	             e.name.data(), static_cast<u32>(s.nia),
	             static_cast<unsigned long long>(s.gpr[3]),
	             static_cast<unsigned long long>(s.gpr[4]),
	             static_cast<unsigned long long>(s.gpr[5]),
	             static_cast<unsigned long long>(s.gpr[6]));
}

// Copies one PpuState's register/control image into another. Both states must
// share the same MemorySpace (the reference member is intentionally skipped).
void copy_state(ppu::PpuState& dst, const ppu::PpuState& src)
{
	dst.gpr = src.gpr;
	dst.fpr = src.fpr;
	dst.lr = src.lr;
	dst.ctr = src.ctr;
	dst.cr = src.cr;
	dst.xer = src.xer;
	dst.fpscr = src.fpscr;
	dst.msr = src.msr;
	dst.srr0 = src.srr0;
	dst.srr1 = src.srr1;
	dst.dar = src.dar;
	dst.dsisr = src.dsisr;
	dst.dec = src.dec;
	dst.vrsave = src.vrsave;
	dst.timebase = src.timebase;
	dst.nia = src.nia;
	dst.syscall = src.syscall;
	dst.halted = src.halted;
	dst.illegal = src.illegal;
	dst.trap = src.trap;
	dst.illegal_pc = src.illegal_pc;
	// The device attachment is part of the thread's context: without it a
	// booted process would execute `.sceStub.text` bytes instead of reaching
	// the registry.
	dst.far_jumps = src.far_jumps;
	dst.kernel = src.kernel;
}

void copy_interrupt_state(ppu::PpuState& dst, const ppu::PpuState& src)
{
	copy_state(dst, src);
	dst.vr = src.vr;
	dst.now_ms = src.now_ms;
	dst.blocked = src.blocked;
	dst.fetch_fault = src.fetch_fault;
	dst.illegal_word = src.illegal_word;
	dst.memory_fault = src.memory_fault;
}

// Default clock: host wall-clock time (sec/nsec since the host epoch). The
// real Cell clock uses its own epoch; the reference model documents the
// approximation. Tests pin a fixed source via `PpuKernel::set_clock`.
void host_clock(u64& sec, u64& nsec)
{
	const auto now = std::chrono::system_clock::now();
	const auto whole = std::chrono::time_point_cast<std::chrono::seconds>(now);
	sec = static_cast<u64>(whole.time_since_epoch().count());
	nsec = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - whole).count());
}

// Writes `v` to guest memory at `ea` big-endian (syscall out-params are
// natural-endian u64s/u32s, and the PPE emulator memory is a raw byte image).
bool write_be_u64(ppu::PpuState& s, u32 ea, u64 v)
{
	if (!s.mem.valid(ea, 8))
	{
		return false;
	}
	u8* p = s.mem.ptr(ea);
	for (u32 i = 0; i < 8; i++)
	{
		p[i] = static_cast<u8>(v >> (8 * (7 - i)));
	}
	return true;
}

bool write_be_u32(ppu::PpuState& s, u32 ea, u32 v)
{
	if (!s.mem.valid(ea, 4))
	{
		return false;
	}
	u8* p = s.mem.ptr(ea);
	for (u32 i = 0; i < 4; i++)
	{
		p[i] = static_cast<u8>(v >> (8 * (3 - i)));
	}
	return true;
}

// Writes a NUL-terminated guest string into a fixed-size buffer, zero-filling
// the remainder so callers never leak stale guest bytes. An empty `size` or an
// invalid range fails without touching guest memory.
static bool write_guest_string(ppu::PpuState& s, u32 ea, u64 size,
                               std::string_view value)
{
	if (ea == 0 || size == 0 || size > 0xffffffffull || !s.mem.valid(ea, static_cast<u32>(size)))
	{
		return false;
	}
	u8* p = s.mem.ptr(ea);
	std::memset(p, 0, static_cast<std::size_t>(size));
	const std::size_t n = std::min<std::size_t>(value.size(), static_cast<std::size_t>(size) - 1);
	std::memcpy(p, value.data(), n);
	return true;
}

u32 read_be_u32(ppu::PpuState& s, u32 ea)
{
	const u8* p = s.mem.cptr(ea);
	return (u32{p[0]} << 24) | (u32{p[1]} << 16) | (u32{p[2]} << 8) | u32{p[3]};
}

// Object-introspection helpers for sys_process_get_number_of_object/get_id.
// The sync-object tables keep destroyed entries (alive = false), so only live
// entries count; dead slots never reuse ids, so a scan yields ascending ids
// exactly like RPCS3's idm `std::set`. Works on any Kernel* vector.
template <typename T>
u32 alive_like(const std::vector<T>& v)
{
	u32 n = 0;
	for (const T& e : v)
	{
		if (e.alive) n++;
	}
	return n;
}

template <typename T>
void collect_alive_ids(const std::vector<T>& v, std::vector<u32>& out)
{
	for (const T& e : v)
	{
		if (e.alive) out.push_back(e.id);
	}
}

u64 read_be_u64(ppu::PpuState& s, u32 ea)
{
	const u8* p = s.mem.cptr(ea);
	u64 v = 0;
	for (u32 i = 0; i < 8; i++)
	{
		v = (v << 8) | u64{p[i]};
	}
	return v;
}

// Resolve a PPU thread entry. On the ELFv1 ABI a function pointer is the
// address of an 8-byte descriptor `{u32 code; u32 toc}`; sys_ppu_thread_create
// callers pass that descriptor, not the code word. Hand-written fixtures pass
// code directly, so fall back when the pointed-to words do not look like a
// descriptor. RPCS3 does this in `ppu_thread_param_t::entry.opd()`.
u64 resolve_entry_opd(ppu::PpuState& s, u64 entry, u64& toc)
{
	toc = 0;
	if (entry > 0xffffffffull || !s.mem.valid(static_cast<u32>(entry), 8))
	{
		return entry;
	}
	const u32 code = read_be_u32(s, static_cast<u32>(entry));
	const u32 candidate_toc = read_be_u32(s, static_cast<u32>(entry) + 4);
	const bool toc_in_range = ((candidate_toc >= 0x00e00000u &&
	                            candidate_toc < 0x01100000u) ||
	                           (s.gpr[2] != 0 && candidate_toc == s.gpr[2])) &&
	                          (candidate_toc & 3u) == 0;
	if (code == 0 || (code & 3u) != 0 || code >= 0x10000000u || !toc_in_range)
	{
		return entry;
	}
	toc = candidate_toc;
	return code;
}

// sys_event_flag_wait/trywait mode validation (RPCS3 `lv2_event_flag::check_mode`).
bool event_flag_mode_ok(u32 mode)
{
	switch (mode & 0xfu)
	{
	case kEventFlagWaitAnd:
	case kEventFlagWaitOr:
		break;
	default:
		return false;
	}
	switch (mode & ~0xfu)
	{
	case 0:
	case kEventFlagWaitClear:
	case kEventFlagWaitClearAll:
		break;
	default:
		return false;
	}
	return true;
}

// Tests `bitptn` against `pattern` for the given mode; on a match, applies the
// CLEAR/CLEAR_ALL side effect and reports the pre-clear pattern via `result`.
bool event_flag_check_pattern(u64& pattern, u64 bitptn, u32 mode, u64& result)
{
	result = pattern;
	const u32 op = mode & 0xfu;
	const bool matched = op == kEventFlagWaitAnd ? (pattern & bitptn) == bitptn
	                                             : (pattern & bitptn) != 0;
	if (!matched)
	{
		return false;
	}
	const u32 clr = mode & ~0xfu;
	if (clr == kEventFlagWaitClear)
	{
		pattern &= ~bitptn;
	}
	else if (clr == kEventFlagWaitClearAll)
	{
		pattern = 0;
	}
	return true;
}

// ---- syscall handlers (LV2 semantics; return value in gpr[3]) -------------

DispatchResult syscall_process_getpid(PpuKernel& k, ppu::PpuState& s)
{
	// sys_process_getpid() -> pid of the executing thread's process. The root
	// process (and every thread it creates) share the kernel `pid_`; spawned
	// children (slice 21+) get their own. A bare kernel (no scheduler table)
	// falls back to `pid_` like the pre-spawn model.
	s.gpr[3] = k.current_pid();
	return DispatchResult::Continue;
}

DispatchResult syscall_process_exit(PpuKernel& k, ppu::PpuState& s)
{
	// _sys_process_exit(status): terminates the process; r3 holds the status.
	// The root process ends the run (RPCS3 exits the emulator). A spawned child
	// process (its pid differs from the kernel's) instead terminates its record
	// and this thread, leaving the root's run to continue.
	const s32 status = static_cast<s32>(static_cast<u32>(s.gpr[3]));
	if (k.current_pid() == k.pid())
	{
		k.set_exit_code(status);
		return DispatchResult::ProcessExit;
	}
	k.mark_process_exited(k.current_pid(), status);
	return DispatchResult::ThreadExit;
}

DispatchResult syscall_time_get_timebase_frequency(PpuKernel&, ppu::PpuState& s)
{
	s.gpr[3] = kTimebaseFrequency;
	return DispatchResult::Continue;
}

DispatchResult syscall_time_get_current_time(PpuKernel& k, ppu::PpuState& s)
{
	// sys_time_get_current_time(u64* sec, u64* nsec): writes two big-endian
	// u64s into guest memory, returns CELL_OK or CELL_EFAULT on bad pointers.
	u64 sec = 0, nsec = 0;
	k.clock()(sec, nsec);
	if (!write_be_u64(s, static_cast<u32>(s.gpr[3]), sec) ||
	    !write_be_u64(s, static_cast<u32>(s.gpr[4]), nsec))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult syscall_tty_read(PpuKernel&, ppu::PpuState& s)
{
	// sys_tty_read(ch, buf, len, u32* nread): there is no host input source, so
	// always "no data available" (nread = 0), like the ps3recomp HLE model.
	const u32 nread_ptr = static_cast<u32>(s.gpr[6]);
	if (nread_ptr != 0)
	{
		write_be_u32(s, nread_ptr, 0);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult syscall_tty_write(PpuKernel& k, ppu::PpuState& s)
{
	// sys_tty_write(ch, buf, len, u32* written): forwards the guest buffer to
	// the host console (default stderr) and reports the byte count.
	const u32 buf = static_cast<u32>(s.gpr[4]);
	const u32 len = static_cast<u32>(s.gpr[5]);
	if (len != 0 && !s.mem.valid(buf, len))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (std::ostream* out = k.console(); out != nullptr && len != 0)
	{
		out->write(reinterpret_cast<const char*>(s.mem.cptr(buf)), len);
	}
	const u32 written_ptr = static_cast<u32>(s.gpr[6]);
	if (written_ptr != 0)
	{
		write_be_u32(s, written_ptr, len);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult syscall_console_write(PpuKernel& k, ppu::PpuState& s)
{
	// sys_console_write(cptr<char> buf, u32 len): RPCS3 leaves this as a `.todo`
	// no-op that returns CELL_OK without touching memory; CellForge forwards the
	// raw guest bytes to the same console sink as sys_tty_write (default
	// stderr). Since the buffer really is read here, an out-of-range buffer with
	// len != 0 faults, and len == 0 never touches the buffer.
	const u32 buf = static_cast<u32>(s.gpr[3]);
	const u32 len = static_cast<u32>(s.gpr[4]);
	if (len != 0 && !s.mem.valid(buf, len))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (std::ostream* out = k.console(); out != nullptr && len != 0)
	{
		out->write(reinterpret_cast<const char*>(s.mem.cptr(buf)), len);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- LV2 syscall registry -------------------------------------------------

// Entries are sorted ascending by id. Unimplemented entries are registered for
// scaffolding (so programs fail with a clear `unhandled syscall N (name)`
// signal instead of "unknown syscall") and grow per milestone.
const SyscallEntry kSyscallTable[] = {
	{1, "sys_process_getpid", 0, true, "returns the caller process id"},
	{2, "sys_process_wait_for_child", 3, true, "waits for a spawned child process"},
	{3, "sys_process_exit", 1, true, "terminates the process with a status code"},
	{4, "sys_process_get_status", 1, true, "queries process status"},
	{5, "sys_process_detach_child", 1, true, "rpcs3 stub: CELL_OK no-op (DBG gate)"},
	{12, "sys_process_get_number_of_object", 2, true, "counts live objects of a given SYS_*_OBJECT type"},
	{13, "sys_process_get_id", 4, true, "lists live object ids of a given type"},
	{14, "sys_process_is_spu_lock_line_reservation_address", 2, true, "checks SPU lock-line reservation legality of an address"},
	{18, "sys_process_getppid", 0, true, "returns the parent process id"},
	{19, "sys_process_kill", 1, true, "rpcs3 stub: CELL_OK no-op (todo)"},
	{21, "_sys_process_spawn", 7, true, "spawns a child process from the registered spawn image"},
	{22, "_sys_process_exit", 3, true, "terminates the process (status, arg2, arg3): alias of sys_process_exit"},
	{23, "sys_process_wait_for_child2", 6, true, "rpcs3 stub: CELL_OK no-op (DBG gate)"},
	{25, "sys_process_get_sdk_version", 2, true, "queries the SDK version"},
	{26, "_sys_process_exit2", 4, true, "exitspawn: boots argv[0] from the synthetic VFS, else exits"},
	{30, "_sys_process_get_paramsfo", 1, true, "reports the host title id (0x40 bytes, string at +1)"},
	{31, "sys_process_get_ppu_guid", 1, true, "reports the caller process identity (its pid)"},
	{41, "sys_ppu_thread_create", 7, true, "creates a virtual PPU thread"},
	{42, "sys_ppu_thread_exit", 1, true, "exits the current thread"},
	{43, "sys_ppu_thread_yield", 0, true, "yields the current thread"},
	{44, "sys_ppu_thread_join", 2, true, "waits for a thread to exit"},
	{45, "sys_ppu_thread_detach", 1, true, "detaches a thread"},
	{46, "sys_ppu_thread_get_join_state", 1, true, "reports whether a thread is joinable"},
	{47, "sys_ppu_thread_set_priority", 2, true, "sets thread priority"},
	{48, "sys_ppu_thread_get_priority", 2, true, "queries thread priority"},
	{49, "sys_ppu_thread_get_stack_information", 1, true, "queries current thread stack info"},
	{50, "sys_ppu_thread_stop", 1, true, "stops a thread (root-stub: existence check)"},
	{51, "sys_ppu_thread_restart", 0, true, "restarts a stopped thread (root-stub: OK)"},
	{52, "_sys_ppu_thread_create", 8, true, "creates a thread in the stopped state"},
	{53, "sys_ppu_thread_start", 1, true, "runs a thread created by _sys_ppu_thread_create"},
	{54, "sys_ppu_thread_atexitspawn", 3, true, "registers a spawn-style atexit hook (dedicated thread on exit)"},
	{55, "sys_ppu_thread_atexitregister", 3, true, "registers an inline atexit hook (runs on the exiting thread)"},
	{56, "sys_ppu_thread_rename", 2, true, "renames a thread"},
	{57, "sys_ppu_thread_recover_page_fault", 1, true, "recovers a suspended page-fault thread"},
	{58, "sys_ppu_thread_get_page_fault_context", 2, true, "snapshots a page-fault thread's context"},
	{59, "sys_ppu_thread_atexitunregister", 2, true, "removes atexit hooks matching func+flags"},
	{60, "sys_ppu_thread_initialize_tls", 2, true, "allocates and copies the TLS image for the current thread"},
	{61, "sys_ppu_thread_destroy_tls", 1, true, "releases the current thread's TLS block"},
	{62, "sys_trace_stop", 1, true, "debug-console trace (stub: ENOSYS)"},
	{63, "sys_trace_update_top_index", 2, true, "debug-console trace (stub: ENOSYS)"},
	{64, "sys_trace_destroy", 1, true, "debug-console trace (stub: ENOSYS)"},
	{65, "sys_trace_drain", 1, true, "debug-console trace (stub: ENOSYS)"},
	{66, "sys_trace_attach_process", 3, true, "debug-console trace (stub: ENOSYS)"},
	{67, "sys_trace_allocate_buffer", 4, true, "debug-console trace (stub: ENOSYS)"},
	{68, "sys_trace_free_buffer", 1, true, "debug-console trace (stub: ENOSYS)"},
	{69, "sys_trace_create2", 5, true, "debug-console trace (stub: ENOSYS)"},
	{70, "sys_timer_create", 1, true, "creates a timer object"},
	{71, "sys_timer_destroy", 1, true, "destroys a timer object"},
	{72, "sys_timer_get_information", 2, true, "reads timer state/expiry/period"},
	{73, "_sys_timer_start", 3, true, "starts a one-shot or periodic timer"},
	{74, "sys_timer_stop", 1, true, "stops a running timer"},
	{75, "sys_timer_connect_event_queue", 6, true, "connects a timer to an event queue"},
	{76, "sys_timer_disconnect_event_queue", 1, true, "disconnects a timer from its queue"},
	{80, "sys_interrupt_tag_create", 3, true, "creates an interrupt tag"},
	{81, "sys_interrupt_tag_destroy", 1, true, "destroys an interrupt tag"},
	{82, "sys_event_flag_create", 3, true, "creates an event flag"},
	{83, "sys_event_flag_destroy", 1, true, "destroys an event flag"},
	{84, "_sys_interrupt_thread_establish", 5, true, "binds a PPU thread as an interrupt handler"},
	{85, "sys_event_flag_wait", 5, true, "waits for a pattern, blocking if unmet"},
	{86, "sys_event_flag_trywait", 4, true, "tests a pattern without blocking"},
	{87, "sys_event_flag_set", 2, true, "sets pattern bits and wakes waiters"},
	{88, "sys_interrupt_thread_eoi", 0, true, "ends an interrupt handler invocation"},
	{89, "_sys_interrupt_thread_disestablish", 2, true, "unbinds an interrupt handler"},
	{90, "sys_semaphore_create", 4, true, "creates a semaphore"},
	{91, "sys_semaphore_destroy", 1, true, "destroys a semaphore"},
	{92, "sys_semaphore_wait", 2, true, "waits for a token, blocking if none"},
	{93, "sys_semaphore_trywait", 1, true, "waits for a token without blocking"},
	{94, "sys_semaphore_post", 2, true, "adds tokens / wakes up to that many waiters"},
	{95, "_sys_lwmutex_create", 5, true, "creates a lightweight mutex"},
	{96, "_sys_lwmutex_destroy", 1, true, "destroys a lightweight mutex"},
	{97, "_sys_lwmutex_lock", 2, true, "locks an lwmutex, blocking if held"},
	{98, "_sys_lwmutex_unlock", 1, true, "unlocks an lwmutex, waking a waiter"},
	{99, "_sys_lwmutex_trylock", 1, true, "locks an lwmutex without blocking"},
	{100, "sys_mutex_create", 2, true, "creates a mutex"},
	{101, "sys_mutex_destroy", 1, true, "destroys a mutex"},
	{102, "sys_mutex_lock", 2, true, "locks a mutex, blocking if held"},
	{103, "sys_mutex_trylock", 1, true, "locks a mutex without blocking"},
	{104, "sys_mutex_unlock", 1, true, "unlocks a mutex"},
	{105, "sys_cond_create", 3, true, "creates a condition variable"},
	{106, "sys_cond_destroy", 1, true, "destroys a condition variable"},
	{107, "sys_cond_wait", 2, true, "waits on a condition variable"},
	{108, "sys_cond_signal", 1, true, "wakes one waiting thread"},
	{109, "sys_cond_signal_all", 1, true, "wakes all waiting threads"},
	{110, "sys_cond_signal_to", 2, true, "wakes one specific waiting thread"},
	{111, "_sys_lwcond_create", 4, true, "creates a lightweight condition variable"},
	{112, "_sys_lwcond_destroy", 1, true, "destroys a lightweight condition variable"},
	{113, "_sys_lwcond_queue_wait", 3, true, "parks a thread and releases its lwmutex"},
	{114, "sys_semaphore_get_value", 2, true, "reads the current semaphore count"},
	{115, "_sys_lwcond_signal", 4, true, "wakes one specific lwcond waiter"},
	{116, "_sys_lwcond_signal_all", 3, true, "wakes all lwcond waiters"},
	{117, "_sys_lwmutex_unlock2", 1, true, "unlocks an lwmutex with an EBUSY handoff"},
	{118, "sys_event_flag_clear", 2, true, "clears event flag pattern bits"},
	{120, "sys_rwlock_create", 2, true, "creates a read-write lock"},
	{121, "sys_rwlock_destroy", 1, true, "destroys a read-write lock"},
	{122, "sys_rwlock_rlock", 2, true, "takes a shared read lock, blocking if exclusive"},
	{123, "sys_rwlock_tryrlock", 1, true, "takes a shared read lock without blocking"},
	{124, "sys_rwlock_runlock", 1, true, "releases a shared read lock"},
	{125, "sys_rwlock_wlock", 2, true, "takes an exclusive write lock, blocking if busy"},
	{126, "sys_rwlock_trywlock", 1, true, "takes an exclusive write lock without blocking"},
	{127, "sys_rwlock_wunlock", 1, true, "releases an exclusive write lock"},
	{128, "sys_event_queue_create", 4, true, "creates an event queue"},
	{129, "sys_event_queue_destroy", 2, true, "destroys an event queue"},
	{130, "sys_event_queue_receive", 3, true, "receives one event, blocking if empty"},
	{131, "sys_event_queue_tryreceive", 4, true, "receives up to N queued events"},
	{132, "sys_event_flag_cancel", 2, true, "cancels all event flag waiters"},
	{133, "sys_event_queue_drain", 1, true, "discards all queued events"},
	{134, "sys_event_port_create", 3, true, "creates an event port"},
	{135, "sys_event_port_destroy", 1, true, "destroys an event port"},
	{136, "sys_event_port_connect_local", 2, true, "connects a local port to a queue"},
	{137, "sys_event_port_disconnect", 1, true, "disconnects an event port"},
	{138, "sys_event_port_send", 4, true, "sends an event through a port"},
	{139, "sys_event_flag_get", 2, true, "reads the current event flag pattern"},
	{141, "sys_timer_usleep", 1, true, "advances the virtual clock by microseconds"},
	{142, "sys_timer_sleep", 1, true, "advances the virtual clock by seconds"},
	{145, "sys_time_get_current_time", 2, true, "writes sec/nsec since the Cell epoch"},
	{147, "sys_time_get_timebase_frequency", 0, true, "returns the PPE timebase frequency (79.8 MHz)"},
	{150, "sys_raw_spu_create_interrupt_tag", 4, true, "creates an interrupt tag on a raw spu class"},
	{151, "sys_raw_spu_set_int_mask", 3, true, "sets a raw spu interrupt class mask"},
	{152, "sys_raw_spu_get_int_mask", 3, true, "reads a raw spu interrupt class mask"},
	{153, "sys_raw_spu_set_int_stat", 3, true, "clears raw spu interrupt class status"},
	{154, "sys_raw_spu_get_int_stat", 3, true, "reads raw spu interrupt class status"},
	{160, "sys_raw_spu_create", 2, true, "creates a raw spu (id = slot index)"},
	{161, "sys_raw_spu_destroy", 1, true, "destroys a raw spu and its class tags"},
	{163, "sys_raw_spu_read_puint_mb", 2, true, "pops the raw spu interrupt mailbox"},
	{166, "sys_spu_thread_set_argument", 2, true, "sets spu thread args (ESRCH: no spu threads exist)"},
	{167, "sys_spu_thread_group_start_on_exit", 1, true, "null_func: returns OK, no-op"},
	{168, "sys_spu_168", 0, true, "unused syscall (uns_func: returns ENOSYS)"},
	{169, "sys_spu_initialize", 2, true, "initializes the spu subsystem limits"},
	{196, "sys_raw_spu_set_spu_cfg", 2, true, "sets raw spu signal-notification config"},
	{197, "sys_raw_spu_get_spu_cfg", 2, true, "reads raw spu signal-notification config"},
	{233, "sys_isolated_spu_create_interrupt_tag", 4, true, "interrupt tag for an isolated spu (ROOT context)"},
	{234, "sys_isolated_spu_set_int_mask", 3, true, "sets an isolated spu interrupt class mask (ROOT context)"},
	{235, "sys_isolated_spu_get_int_mask", 3, true, "reads an isolated spu interrupt class mask (ROOT context)"},
	{236, "sys_isolated_spu_set_int_stat", 3, true, "clears isolated spu interrupt class status (ROOT context)"},
	{237, "sys_isolated_spu_get_int_stat", 3, true, "reads isolated spu interrupt class status (ROOT context)"},
	{240, "sys_isolated_spu_read_puint_mb", 2, true, "pops an isolated spu interrupt mailbox (ROOT context)"},
	{300, "sys_vm_memory_map",       6, true, "maps a virtual memory region (vsize, psize, cid, flag, policy, addr*)"},
	{301, "sys_vm_unmap",            1, true, "unmaps a virtual memory region (addr)"},
	{302, "sys_vm_append_memory",    2, true, "appends memory to a mapped region (addr, size)"},
	{303, "sys_vm_return_memory",    2, true, "returns memory from a mapped region (addr, size)"},
	{304, "sys_vm_lock",             2, true, "locks a virtual memory region (addr, size)"},
	{305, "sys_vm_unlock",           2, true, "unlocks a virtual memory region (addr, size)"},
	{306, "sys_vm_touch",            2, true, "touches pages of a mapped region (addr, size)"},
	{307, "sys_vm_flush",            2, true, "flushes a mapped region to backing (addr, size)"},
	{308, "sys_vm_invalidate",       2, true, "invalidates a mapped region (addr, size)"},
	{309, "sys_vm_store",            2, true, "stores a mapped region (addr, size)"},
	{310, "sys_vm_sync",             2, true, "syncs a mapped region (addr, size)"},
	{311, "sys_vm_test",             2, true, "returns region status (addr, result*)"},
	{312, "sys_vm_get_statistics",   2, true, "reads vm statistics (addr, stat*)"},
	{313, "sys_vm_memory_map_different", 6, true, "maps the same physical backing at a different address"},
	{324, "sys_memory_container_create", 2, true, "creates a user memory container"},
	{325, "sys_memory_container_destroy", 1, true, "destroys a user memory container (EBUSY while charged)"},
	{326, "sys_mmapper_allocate_fixed_address", 0, true, "reserves the fixed mapper window (0xB0000000)"},
	{327, "sys_mmapper_enable_page_fault_notification", 2, true, "arms a page-fault event port on an area (start, queue)"},
	{328, "sys_mmapper_allocate_shared_memory_from_container_ext", 7, true, "creates shared memory charged to a container (shared raw basis)"},
	{329, "sys_mmapper_free_shared_memory", 1, true, "releases a shared-memory object (EBUSY while mapped)"},
	{330, "sys_mmapper_allocate_address", 4, true, "reserves an aligned range of the mapper window"},
	{331, "sys_mmapper_free_address", 1, true, "releases a reserved mapper range (EBUSY while mapped)"},
	{332, "sys_mmapper_allocate_shared_memory", 4, true, "creates shared memory charged to the default container"},
	{333, "sys_mmapper_set_shared_memory_flag", 0, true, "null_func: returns OK, no-op"},
	{334, "sys_mmapper_map_shared_memory", 3, true, "maps shared memory at a fixed address in an area"},
	{335, "sys_mmapper_unmap_shared_memory", 2, true, "unmaps shared memory (returns its id)"},
	{336, "sys_mmapper_change_address_access_right", 2, true, "returns OK, no-op (as in RPCS3)"},
	{337, "sys_mmapper_search_and_map", 4, true, "maps shared memory into the first aligned free slot"},
	{338, "sys_mmapper_get_shared_memory_attribute", 0, true, "null_func: returns OK, no-op"},
	{339, "sys_mmapper_allocate_shared_memory_ext", 6, true, "creates shared memory from raw local entries"},
	{341, "sys_memory_container_create2", 2, true, "DBG duplicate of sys_memory_container_create"},
	{342, "sys_memory_container_destroy2", 1, true, "DBG duplicate of sys_memory_container_destroy"},
	{343, "sys_memory_container_get_size", 2, true, "queries a container's total and available memory"},
	{344, "sys_memory_budget_set", 0, true, "null_func: returns OK, no-op"},
	{345, "sys_memory_container_destroy_parent_with_childs", 1, true, "destroys a container (must_0 must be zero)"},
	{348, "sys_memory_allocate", 3, true, "allocates user memory"},
	{349, "sys_memory_free", 1, true, "frees user memory"},
	{350, "sys_memory_allocate_from_container", 4, true, "allocates user memory charged to a container"},
	{351, "sys_memory_get_page_attribute", 2, true, "reads the page protections of an address"},
	{352, "sys_memory_get_user_memory_size", 1, true, "queries user memory totals"},
	{353, "sys_memory_get_user_memory_stat", 0, true, "todo no-op: returns OK, writes nothing"},
	{356, "sys_memory_allocate_colored", 0, true, "null_func: returns OK, no-op"},
	{361, "sys_memory_allocate_from_container_colored", 0, true, "null_func: returns OK, no-op"},
	{362, "sys_mmapper_allocate_shared_memory_from_container", 5, true, "creates shared memory charged to a named container"},
	{372, "_sys_game_watchdog_start", 1, true, "arms the system watchdog (EABORT while armed)"},
	{373, "_sys_game_watchdog_stop", 0, true, "disarms the system watchdog"},
	{374, "_sys_game_watchdog_clear", 0, true, "resets the watchdog timer (EABORT if idle)"},
	{375, "_sys_game_set_system_sw_version", 1, true, "stores the console sw version (ROOT-gated)"},
	{376, "_sys_game_get_system_sw_version", 0, true, "reads the console sw version"},
	{383, "sys_game_get_temperature", 0, true, "RPCS3 NULL_FUNC: CELL_OK no-op"},
	{398, "sys_console_write", 2, true, "writes a diagnostic message to the console"},
	{402, "sys_tty_read", 4, true, "reads from the TTY (no input available)"},
	{403, "sys_tty_write", 4, true, "writes to the TTY (host stderr)"},
	{410, "_sys_game_board_storage_read", 2, true, "reads the 16-byte board-storage flash window"},
	{411, "_sys_game_board_storage_write", 2, true, "writes the 16-byte board-storage flash window"},
	{412, "_sys_game_get_rtc_status", 1, true, "writes 0 into the rtc status out-param"},
	{461, "_sys_prx_get_module_id_by_address", 1, true, "returns the module covering an address (no segments: UNKNOWN_MODULE)"},
	{463, "_sys_prx_load_module_by_fd", 4, true, "registers a module from an open descriptor (offset view)"},
	{464, "_sys_prx_load_module_on_memcontainer_by_fd", 5, true, "registers a module from a descriptor (memcontainer ignored)"},
	{465, "_sys_prx_load_module_list", 5, true, "registers a list of modules, rolling back on failure"},
	{466, "_sys_prx_load_module_list_on_memcontainer", 6, true, "registers a module list (memcontainer ignored)"},
	{467, "sys_prx_get_ppu_guid", 0, true, "returns the ppu guid (RPCS3 todo, returns OK)"},
	{480, "sys_prx_load_module", 3, true, "registers a module from a VFS file and returns its id"},
	{481, "_sys_prx_start_module", 3, true, "starts a loaded module (two-phase cmd protocol)"},
	{482, "_sys_prx_stop_module", 3, true, "stops a started module (two-phase cmd protocol)"},
	{483, "_sys_prx_unload_module", 3, true, "unloads an initialized or stopped module"},
	{494, "_sys_prx_get_module_list", 2, true, "lists loaded module ids into an option struct"},
	{495, "_sys_prx_get_module_info", 3, true, "fills a module info struct by id"},
	{496, "_sys_prx_get_module_id_by_name", 3, true, "resolves a module id from its name"},
	{497, "_sys_prx_load_module_on_memcontainer", 4, true, "registers a module (memcontainer ignored)"},
	{498, "_sys_prx_start", 0, true, "no-arg start helper (RPCS3 todo, returns OK)"},
	{499, "_sys_prx_stop", 0, true, "no-arg stop helper (RPCS3 todo, returns OK)"},
	{800, "sys_fs_test", 6, true, "copies a descriptor's name into a guest buffer"},
	{801, "sys_fs_open", 6, true, "opens a filesystem object"},
	{802, "sys_fs_read", 5, true, "reads bytes from a file descriptor"},
	{803, "sys_fs_write", 5, true, "writes bytes to a file descriptor"},
	{804, "sys_fs_close", 1, true, "closes a file descriptor"},
	{805, "sys_fs_opendir", 2, true, "opens a directory for enumeration"},
	{806, "sys_fs_readdir", 3, true, "reads the next directory entry"},
	{807, "sys_fs_closedir", 1, true, "closes a directory descriptor"},
	{808, "sys_fs_stat", 2, true, "queries file metadata by path"},
	{809, "sys_fs_fstat", 2, true, "queries file metadata by descriptor"},
	{810, "sys_fs_link", 2, true, "creates a hard link (no-op, as in RPCS3)"},
	{811, "sys_fs_mkdir", 2, true, "creates a directory"},
	{812, "sys_fs_rename", 2, true, "renames a file or directory"},
	{813, "sys_fs_rmdir", 1, true, "removes an empty directory"},
	{814, "sys_fs_unlink", 1, true, "removes a file"},
	{815, "sys_fs_utime", 2, true, "sets file access/modification times (not tracked)"},
	{816, "sys_fs_access", 2, true, "checks path accessibility (no-op, as in RPCS3)"},
	{817, "sys_fs_fcntl", 4, true, "descriptor control (offset I/O, free size)"},
	{818, "sys_fs_lseek", 4, true, "repositions a file descriptor"},
	{819, "sys_fs_fdatasync", 1, true, "flushes a descriptor's data"},
	{820, "sys_fs_fsync", 1, true, "flushes a descriptor"},
	{821, "sys_fs_fget_block_size", 5, true, "queries block size by descriptor"},
	{822, "sys_fs_get_block_size", 4, true, "queries block size by path"},
	{831, "sys_fs_truncate", 2, true, "truncates or extends a file by path"},
	{832, "sys_fs_ftruncate", 2, true, "truncates or extends a file by descriptor"},
	{988, "sys_dbg_ppu_exception_handler", 1, true, "debug PPU exception handler (stub: CELL_OK)"},
};

static_assert(std::size(kSyscallTable) > 0, "empty syscall table");

constexpr bool entries_sorted()
{
	for (std::size_t i = 1; i < std::size(kSyscallTable); i++)
	{
		if (kSyscallTable[i].id <= kSyscallTable[i - 1].id)
		{
			return false;
		}
	}
	return true;
}

static_assert(entries_sorted(), "syscall table must be sorted ascending by id");

} // namespace

const SyscallEntry* syscall_table()
{
	return kSyscallTable;
}

std::size_t syscall_table_size()
{
	return std::size(kSyscallTable);
}

const SyscallEntry* syscall_lookup(u32 id)
{
	const auto it = std::lower_bound(
	    kSyscallTable,
	    kSyscallTable + std::size(kSyscallTable),
	    id,
	    [](const SyscallEntry& e, u32 value) { return e.id < value; });
	if (it == kSyscallTable + std::size(kSyscallTable) || it->id != id)
	{
		return nullptr;
	}
	return it;
}

PpuKernel::PpuKernel()
	: pid_(1),
	  exit_code_(0),
	  clock_(host_clock),
	  console_(&std::cerr)
{
	board_storage_.fill(0xFF); // RPCS3 seeds the board-storage flash with 0xFF
	reset_storage_mounts();
	reset_memory();
	reset_mmapper();
	reset_fs();
	reset_prx();
	reset_gcm();
}

PpuKernel::~PpuKernel()
{
	// A guest SPU is still attached to its MemorySpace at this point: boot_elf
	// declares the MemorySpace first, so it outlives this kernel, and a kernel
	// destroyed mid-run would otherwise leave that window pointing at a device
	// this destructor is about to free. Clearing it needs the pointer the slots
	// recorded rather than a member of ours, which is what release_spu uses.
	for (KernelSpu& spu : spus_)
	{
		release_spu(spu);
	}
}

void PpuKernel::release_spu(KernelSpu& spu)
{
	// Clear the window first: `regs` is what MemorySpace holds, so this has to
	// happen while `regs` is still alive. There is no detach_mmio --
	// attach_mmio(slot, nullptr) is the only way -- and getting this wrong does
	// not fault here, it faults on the next guest access to the slot.
	if (spu.mmio_mem != nullptr && spu.regs != nullptr)
	{
		spu.mmio_mem->attach_mmio(spu.id, nullptr);
		// The local-store half borrows `spu.state`, so it has to go at the same
		// time and for the same reason as the register half.
		spu.mmio_mem->attach_local_store(spu.id, nullptr);
	}
	spu.mmio_mem = nullptr;
	// Then the device, which borrows the state, then the state itself. Both are
	// reset explicitly rather than left to reverse declaration order.
	spu.regs.reset();
	spu.state.reset();
}

void PpuKernel::reset_memory()
{
	mem_allocs_.clear();
	mem_free_.clear();
	mem_free_.push_back(KernelMemRange{kUserAllocStart, kUserAllocEnd - kUserAllocStart});
	for (const KernelMemRange& r : mem_reserved_)
	{
		subtract_reserved_range(r);
	}
	mem_containers_.clear();
	mem_default_used_ = kPrimaryStackSize; // primary stack reservation (RPCS3 take())
}

void PpuKernel::subtract_reserved_range(const KernelMemRange& res)
{
	std::vector<KernelMemRange> out;
	const u64 ra = res.addr;
	const u64 rb = ra + res.size;
	for (const KernelMemRange& r : mem_free_)
	{
		const u64 a = r.addr;
		const u64 b = a + r.size;
		if (rb <= a || ra >= b)
		{
			out.push_back(r);
			continue;
		}
		if (a < ra)
		{
			out.push_back(KernelMemRange{static_cast<u32>(a), static_cast<u32>(ra - a)});
		}
		if (rb < b)
		{
			out.push_back(KernelMemRange{static_cast<u32>(rb), static_cast<u32>(b - rb)});
		}
	}
	mem_free_.swap(out);
}

void PpuKernel::reserve_user_memory_range(u32 addr, u64 size)
{
	const u64 start = std::max<u64>(addr, kUserAllocStart);
	const u64 end = std::min<u64>(static_cast<u64>(addr) + size, kUserAllocEnd);
	if (start >= end)
	{
		return;
	}
	mem_reserved_.push_back(KernelMemRange{static_cast<u32>(start), static_cast<u32>(end - start)});
	std::sort(mem_reserved_.begin(), mem_reserved_.end(),
	          [](const KernelMemRange& a, const KernelMemRange& b) { return a.addr < b.addr; });
	std::vector<KernelMemRange> merged;
	for (const KernelMemRange& r : mem_reserved_)
	{
		if (!merged.empty() &&
		    static_cast<u64>(merged.back().addr) + merged.back().size >= r.addr)
		{
			const u64 merged_end = std::max<u64>(
				static_cast<u64>(merged.back().addr) + merged.back().size,
				static_cast<u64>(r.addr) + r.size);
			merged.back().size = static_cast<u32>(merged_end - merged.back().addr);
		}
		else
		{
			merged.push_back(r);
		}
	}
	mem_reserved_.swap(merged);
	for (const KernelMemRange& r : mem_reserved_)
	{
		subtract_reserved_range(r);
	}
}

void PpuKernel::reset_mmapper()
{
	mmap_areas_.clear();
	mmap_shms_.clear();
	mmap_pf_.clear();
	next_mmap_shm_id_ = kMmapShmIdBase;
}

void PpuKernel::reset_run_state()
{
	// Rebuild every kernel object table for a fresh run or a _sys_process_exit2
	// reboot. The synthetic VFS and the virtual clock survive this call: a real
	// HDD persists across a console reboot, so `_sys_process_exit2` reuses the
	// files; `run` separately clears them (reset_fs / clock) for a clean boot.
	threads_.clear();
	ready_.clear();
	next_tid_ = 1;
	stack_cur_ = kStackRegionEnd;
	mutexes_.clear();
	conds_.clear();
	semaphores_.clear();
	rwlocks_.clear();
	event_queues_.clear();
	event_ports_.clear();
	event_flags_.clear();
	lwmutexes_.clear();
	lwconds_.clear();
	timers_.clear();
	int_tags_.clear();
	int_servs_.clear();
	// Release before clear, not after: spus_ owns the SpuState each slot's
	// register device borrows, and MemorySpace::mmio_ still points at those
	// devices. `_sys_process_exit2` calls this while the guest's MemorySpace is
	// very much alive, so a plain clear() would leave that window dangling and
	// the failure would surface on the next process's access to the slot rather
	// than here.
	for (KernelSpu& spu : spus_)
	{
		release_spu(spu);
	}
	spus_.clear();
	launched_spu_elfs_.clear();
	spu_initialized_ = false;
	spu_max_raw_ = 0;
	reset_memory();
	reset_mmapper();
	reset_prx();
	reset_gcm();
	content_dir_.clear();
	video_out_resolution_id_ = kCellVideoOutResolution720;
	video_out_aspect_ = kCellVideoOutAspect16x9;
	video_out_format_ = 0;
	video_out_pitch_ = 1280u * 4u;
	std::fill(std::begin(sysutil_callbacks_), std::end(sysutil_callbacks_), 0u);
	std::fill(std::begin(sysutil_userdata_), std::end(sysutil_userdata_), 0u);
	sysutil_pending_callbacks_.clear();
	sysutil_callback_read_count_ = 0;
	sysutil_drawing_cb_started_ = false;
	sysutil_host_drawing_active_ = false;
	sysutil_host_menu_active_ = false;
	sysutil_host_exit_requested_ = false;
	next_sync_id_ = 1;
	performance_ = {};
	sys_heaps_.clear();
	next_sys_heap_id_ = 1;
	process_sdk_version_ = 0;
	processes_.clear();
	next_pid_ = pid_ + 1;
	processes_.push_back(PpuProcess{pid_, 0, true, 0, {}});
}

void PpuKernel::reset_fs_descriptors()
{
	// Drop the descriptors a dead program left open while keeping the synthetic
	// VFS behind them (files + explicit directories) for the next program.
	fs_dirs_.clear();
	fs_fds_.clear();
	next_fd_ = 1;
}

const SyscallEntry* PpuKernel::lookup(u32 id) const
{
	return kernel::syscall_lookup(id);
}

DispatchOutcome PpuKernel::dispatch(ppu::PpuState& state)
{
	const u32 id = static_cast<u32>(state.syscall);
	const SyscallEntry* e = lookup(id);
	if (e == nullptr || !e->implemented)
	{
		return {};
	}
	trace_syscall(state, *e);

	// The thread and mutex/cond wait syscalls manage the scheduler table built
	// by `run`; a bare state (no table) can only service the object creators,
	// which need no current-thread context.
	if (threads_.empty() &&
	    (id == kSysPpuThreadExit || id == kSysPpuThreadYield ||
	     id == kSysPpuThreadJoin || id == kSysPpuThreadDetach ||
	     id == kSysPpuThreadAtexitSpawn || id == kSysPpuThreadAtexitRegister ||
	     id == kSysPpuThreadAtexitUnregister ||
	     id == kSysPpuThreadInitializeTls || id == kSysPpuThreadDestroyTls ||
	     id == kSysMutexLock || id == kSysMutexTrylock ||
	     id == kSysMutexUnlock || id == kSysCondWait ||
	     id == kSysSemaphoreWait ||
	     id == kSysRwlockRlock || id == kSysRwlockTrywlock ||
	     id == kSysRwlockWlock || id == kSysRwlockWunlock ||
	     id == kSysEventFlagWait || id == kSysLwmutexLock))
	{
		return {};
	}

	switch (id)
	{
	case kSysProcessGetpid:            return {true, syscall_process_getpid(*this, state)};
	case kSysProcessWaitForChild:      return {true, handle_process_wait_for_child(state)};
	case kSysProcessExit:              return {true, syscall_process_exit(*this, state)};
	case kSysProcessGetStatus:         return {true, handle_process_get_status(state)};
	case kSysProcessDetachChild:       return {true, handle_process_detach_child(state)};
	case kSysProcessGetNumberOfObject: return {true, handle_process_get_number_of_object(state)};
	case kSysProcessGetId:             return {true, handle_process_get_id(state)};
	case kSysProcessIsSpuLockLineReservationAddress: return {true, handle_process_is_spu_lock_line_reservation_address(state)};
	case kSysProcessGetppid:           return {true, handle_process_getppid(state)};
	case kSysProcessKill:              return {true, handle_process_kill(state)};
	case kSysProcessSpawn:             return {true, handle_process_spawn(state)};
	case kSysProcessExitLegacy:        return {true, syscall_process_exit(*this, state)};
	case kSysProcessWaitForChild2:     return {true, handle_process_wait_for_child2(state)};
	case kSysProcessGetSdkVersion:     return {true, handle_process_get_sdk_version(state)};
	case kSysProcessExit2:             return {true, handle_process_exit2(state)};
	case kSysProcessGetParamsfo:       return {true, handle_process_get_paramsfo(state)};
	case kSysProcessGetPpuGuid:        return {true, handle_process_get_ppu_guid(state)};
	case kSysGameWatchdogStart:        return {true, handle_game_watchdog_start(state)};
	case kSysGameWatchdogStop:         return {true, handle_game_watchdog_stop(state)};
	case kSysGameWatchdogClear:        return {true, handle_game_watchdog_clear(state)};
	case kSysGameSetSystemSwVersion:   return {true, handle_game_set_system_sw_version(state)};
	case kSysGameGetSystemSwVersion:   return {true, handle_game_get_system_sw_version(state)};
	case kSysGameGetTemperature:       return {true, handle_game_get_temperature(state)};
	case kSysGameBoardStorageRead:     return {true, handle_game_board_storage_read(state)};
	case kSysGameBoardStorageWrite:    return {true, handle_game_board_storage_write(state)};
	case kSysGameGetRtcStatus:         return {true, handle_game_get_rtc_status(state)};
	case kSysPpuThreadCreate:          return {true, handle_ppu_thread_create(state)};
	case kSysPpuThreadExit:            return {true, handle_ppu_thread_exit(state)};
	case kSysPpuThreadYield:           return {true, handle_ppu_thread_yield(state)};
	case kSysPpuThreadJoin:            return {true, handle_ppu_thread_join(state)};
	case kSysPpuThreadDetach:          return {true, handle_ppu_thread_detach(state)};
	case kSysPpuThreadGetJoinState:    return {true, handle_ppu_thread_get_join_state(state)};
	case kSysPpuThreadSetPriority:     return {true, handle_ppu_thread_set_priority(state)};
	case kSysPpuThreadGetPriority:     return {true, handle_ppu_thread_get_priority(state)};
	case kSysPpuThreadGetStackInformation: return {true, handle_ppu_thread_get_stack_information(state)};
	case kSysPpuThreadStop:        return {true, handle_ppu_thread_stop(state)};
	case kSysPpuThreadRestart:     return {true, handle_ppu_thread_restart(state)};
	case kSysPpuThreadCreateDebug: return {true, handle_ppu_thread_create_debug(state)};
	case kSysPpuThreadStart:       return {true, handle_ppu_thread_start(state)};
	case kSysPpuThreadAtexitSpawn:   return {true, handle_ppu_thread_atexitspawn(state)};
	case kSysPpuThreadAtexitRegister:return {true, handle_ppu_thread_atexitregister(state)};
	case kSysPpuThreadAtexitUnregister: return {true, handle_ppu_thread_atexitunregister(state)};
	case kSysPpuThreadInitializeTls:   return {true, handle_ppu_thread_initialize_tls(state)};
	case kSysPpuThreadDestroyTls:      return {true, handle_ppu_thread_destroy_tls(state)};
	case kSysTraceStop:              return {true, handle_trace_stub(state)};
	case kSysTraceUpdateTopIndex:    return {true, handle_trace_stub(state)};
	case kSysTraceDestroy:           return {true, handle_trace_stub(state)};
	case kSysTraceDrain:             return {true, handle_trace_stub(state)};
	case kSysTraceAttachProcess:     return {true, handle_trace_stub(state)};
	case kSysTraceAllocateBuffer:    return {true, handle_trace_stub(state)};
	case kSysTraceFreeBuffer:        return {true, handle_trace_stub(state)};
	case kSysTraceCreate2:           return {true, handle_trace_stub(state)};
	case kSysDbgPpuExceptionHandler: return {true, handle_dbg_stub(state)};
	case kSysPpuThreadRename:          return {true, handle_ppu_thread_rename(state)};
	case kSysPpuThreadRecoverPageFault:return {true, handle_ppu_thread_recover_page_fault(state)};
	case kSysPpuThreadGetPageFaultContext: return {true, handle_ppu_thread_get_page_fault_context(state)};
	case kSysMemoryContainerCreate:   return {true, handle_memory_container_create(state)};
	case kSysMemoryContainerDestroy:   return {true, handle_memory_container_destroy(state)};
	case kSysMemoryContainerCreate2:  return {true, handle_memory_container_create(state)};   // DBG dup
	case kSysMemoryContainerDestroy2: return {true, handle_memory_container_destroy(state)}; // DBG dup
	case kSysMemoryContainerGetSize:  return {true, handle_memory_container_get_size(state)};
	case kSysMemoryBudgetSet:         return {true, handle_memory_null_noop(state)};
	case kSysMemoryContainerDestroyParentWithChilds: return {true, handle_memory_container_destroy_parent(state)};
	case kSysMemoryAllocate:          return {true, handle_memory_allocate(state)};
	case kSysMemoryFree:              return {true, handle_memory_free(state)};
	case kSysMemoryAllocateFromContainer: return {true, handle_memory_allocate_from_container(state)};
	case kSysMemoryGetPageAttribute:  return {true, handle_memory_get_page_attribute(state)};
	case kSysMemoryGetUserMemorySize: return {true, handle_memory_get_user_memory_size(state)};
	case kSysMemoryGetUserMemoryStat: return {true, handle_memory_null_noop(state)};
	case kSysMemoryAllocateColored:   return {true, handle_memory_null_noop(state)};
	case kSysMemoryAllocateFromContainerColored: return {true, handle_memory_null_noop(state)};
	case kSysMmapperAllocateAddress:  return {true, handle_mmapper_allocate_address(state)};
	case kSysMmapperAllocateFixedAddress: return {true, handle_mmapper_allocate_fixed_address(state)};
	case kSysMmapperFreeAddress:      return {true, handle_mmapper_free_address(state)};
	case kSysMmapperAllocateSharedMemory: return {true, handle_mmapper_allocate_shared_memory(state)};
	case kSysMmapperAllocateSharedMemoryExt: return {true, handle_mmapper_allocate_shared_memory_ext(state)};
	case kSysMmapperAllocateSharedMemoryFromContainer: return {true, handle_mmapper_allocate_shared_memory_from_container(state)};
	case kSysMmapperAllocateSharedMemoryFromContainerExt: return {true, handle_mmapper_allocate_shared_memory_from_container_ext(state)};
	case kSysMmapperFreeSharedMemory: return {true, handle_mmapper_free_shared_memory(state)};
	case kSysMmapperMapSharedMemory:  return {true, handle_mmapper_map_shared_memory(state)};
	case kSysMmapperUnmapSharedMemory: return {true, handle_mmapper_unmap_shared_memory(state)};
	case kSysMmapperSearchAndMap:     return {true, handle_mmapper_search_and_map(state)};
	case kSysMmapperSetSharedMemoryFlag: return {true, handle_mmapper_set_shared_memory_flag(state)};
	case kSysMmapperGetSharedMemoryAttribute: return {true, handle_mmapper_get_shared_memory_attribute(state)};
	case kSysMmapperChangeAddressAccessRight: return {true, handle_mmapper_change_address_access_right(state)};
	case kSysMmapperEnablePageFaultNotification: return {true, handle_mmapper_enable_page_fault_notification(state)};
	case kSysPrxGetModuleIdByAddress: return {true, handle_prx_get_module_id_by_address(state)};
	case kSysPrxLoadModuleByFd:       return {true, handle_prx_load_module_by_fd(state)};
	case kSysPrxLoadModuleOnMemcontainerByFd: return {true, handle_prx_load_module_on_memcontainer_by_fd(state)};
	case kSysPrxLoadModuleList:       return {true, handle_prx_load_module_list(state)};
	case kSysPrxLoadModuleListOnMemcontainer: return {true, handle_prx_load_module_list_on_memcontainer(state)};
	case kSysPrxGetPpuGuid:           return {true, handle_prx_get_ppu_guid(state)};
	case kSysPrxLoadModule:           return {true, handle_prx_load_module(state)};
	case kSysPrxStartModule:          return {true, handle_prx_start_module(state)};
	case kSysPrxStopModule:           return {true, handle_prx_stop_module(state)};
	case kSysPrxUnloadModule:         return {true, handle_prx_unload_module(state)};
	case kSysPrxGetModuleList:        return {true, handle_prx_get_module_list(state)};
	case kSysPrxGetModuleInfo:        return {true, handle_prx_get_module_info(state)};
	case kSysPrxGetModuleIdByName:    return {true, handle_prx_get_module_id_by_name(state)};
	case kSysPrxLoadModuleOnMemcontainer: return {true, handle_prx_load_module_on_memcontainer(state)};
	case kSysPrxStart:                return {true, handle_prx_start(state)};
	case kSysPrxStop:                 return {true, handle_prx_stop(state)};
	case kSysConsoleWrite:            return {true, syscall_console_write(*this, state)};
	case kSysFsTest:                  return {true, handle_fs_test(state)};
	case kSysFsOpen:                  return {true, handle_fs_open(state)};
	case kSysFsRead:                  return {true, handle_fs_read(state)};
	case kSysFsWrite:                 return {true, handle_fs_write(state)};
	case kSysFsClose:                 return {true, handle_fs_close(state)};
	case kSysFsOpendir:               return {true, handle_fs_opendir(state)};
	case kSysFsReaddir:               return {true, handle_fs_readdir(state)};
	case kSysFsClosedir:              return {true, handle_fs_closedir(state)};
	case kSysFsStat:                  return {true, handle_fs_stat(state)};
	case kSysFsFstat:                 return {true, handle_fs_fstat(state)};
	case kSysFsLseek:                 return {true, handle_fs_lseek(state)};
	case kSysFsTruncate:              return {true, handle_fs_truncate(state)};
	case kSysFsFtruncate:             return {true, handle_fs_ftruncate(state)};
	case kSysFsLink:                  return {true, handle_fs_link(state)};
	case kSysFsMkdir:                 return {true, handle_fs_mkdir(state)};
	case kSysFsRename:                return {true, handle_fs_rename(state)};
	case kSysFsRmdir:                 return {true, handle_fs_rmdir(state)};
	case kSysFsUnlink:                return {true, handle_fs_unlink(state)};
	case kSysFsUtime:                 return {true, handle_fs_utime(state)};
	case kSysFsAccess:                return {true, handle_fs_access(state)};
	case kSysFsFcntl:                 return {true, handle_fs_fcntl(state)};
	case kSysFsFdatasync:             return {true, handle_fs_fsync(state)};
	case kSysFsFsync:                 return {true, handle_fs_fsync(state)};
	case kSysFsFgetBlockSize:         return {true, handle_fs_fget_block_size(state)};
	case kSysFsGetBlockSize:          return {true, handle_fs_get_block_size(state)};
	case kSysMutexCreate:              return {true, handle_mutex_create(state)};
	case kSysMutexDestroy:             return {true, handle_mutex_destroy(state)};
	case kSysMutexLock:                return {true, handle_mutex_lock(state)};
	case kSysMutexTrylock:             return {true, handle_mutex_trylock(state)};
	case kSysMutexUnlock:              return {true, handle_mutex_unlock(state)};
	case kSysCondCreate:               return {true, handle_cond_create(state)};
	case kSysCondDestroy:              return {true, handle_cond_destroy(state)};
	case kSysCondWait:                 return {true, handle_cond_wait(state)};
	case kSysCondSignal:               return {true, handle_cond_signal(state)};
	case kSysCondSignalAll:            return {true, handle_cond_signal_all(state)};
	case kSysCondSignalTo:             return {true, handle_cond_signal_to(state)};
	case kSysLwcondCreate:             return {true, handle_lwcond_create(state)};
	case kSysLwcondDestroy:            return {true, handle_lwcond_destroy(state)};
	case kSysLwcondQueueWait:          return {true, handle_lwcond_queue_wait(state)};
	case kSysLwcondSignal:             return {true, handle_lwcond_signal(state)};
	case kSysLwcondSignalAll:          return {true, handle_lwcond_signal_all(state)};
	case kSysSemaphoreCreate:          return {true, handle_semaphore_create(state)};
	case kSysSemaphoreDestroy:         return {true, handle_semaphore_destroy(state)};
	case kSysSemaphoreWait:            return {true, handle_semaphore_wait(state)};
	case kSysSemaphoreTrywait:         return {true, handle_semaphore_trywait(state)};
	case kSysSemaphorePost:            return {true, handle_semaphore_post(state)};
	case kSysSemaphoreGetValue:        return {true, handle_semaphore_get_value(state)};
	case kSysRwlockCreate:             return {true, handle_rwlock_create(state)};
	case kSysRwlockDestroy:            return {true, handle_rwlock_destroy(state)};
	case kSysRwlockRlock:              return {true, handle_rwlock_rlock(state)};
	case kSysRwlockTryrlock:           return {true, handle_rwlock_tryrlock(state)};
	case kSysRwlockRunlock:            return {true, handle_rwlock_runlock(state)};
	case kSysRwlockWlock:              return {true, handle_rwlock_wlock(state)};
	case kSysRwlockTrywlock:           return {true, handle_rwlock_trywlock(state)};
	case kSysRwlockWunlock:            return {true, handle_rwlock_wunlock(state)};
	case kSysEventQueueCreate:         return {true, handle_event_queue_create(state)};
	case kSysEventQueueDestroy:        return {true, handle_event_queue_destroy(state)};
	case kSysEventQueueReceive:        return {true, handle_event_queue_receive(state)};
	case kSysEventQueueTryreceive:     return {true, handle_event_queue_tryreceive(state)};
	case kSysEventQueueDrain:          return {true, handle_event_queue_drain(state)};
	case kSysEventPortCreate:          return {true, handle_event_port_create(state)};
	case kSysEventPortDestroy:         return {true, handle_event_port_destroy(state)};
	case kSysEventPortConnectLocal:    return {true, handle_event_port_connect_local(state)};
	case kSysEventPortDisconnect:      return {true, handle_event_port_disconnect(state)};
	case kSysEventPortSend:            return {true, handle_event_port_send(state)};
	case kSysEventFlagCreate:          return {true, handle_event_flag_create(state)};
	case kSysEventFlagDestroy:         return {true, handle_event_flag_destroy(state)};
	case kSysEventFlagWait:            return {true, handle_event_flag_wait(state)};
	case kSysEventFlagTrywait:         return {true, handle_event_flag_trywait(state)};
	case kSysEventFlagSet:             return {true, handle_event_flag_set(state)};
	case kSysEventFlagClear:           return {true, handle_event_flag_clear(state)};
	case kSysEventFlagCancel:          return {true, handle_event_flag_cancel(state)};
	case kSysEventFlagGet:             return {true, handle_event_flag_get(state)};
	case kSysLwmutexCreate:            return {true, handle_lwmutex_create(state)};
	case kSysLwmutexDestroy:           return {true, handle_lwmutex_destroy(state)};
	case kSysLwmutexLock:              return {true, handle_lwmutex_lock(state)};
	case kSysLwmutexUnlock:            return {true, handle_lwmutex_unlock(state)};
	case kSysLwmutexTrylock:           return {true, handle_lwmutex_trylock(state)};
	case kSysLwmutexUnlock2:           return {true, handle_lwmutex_unlock2(state)};
	case kSysTimerCreate:              return {true, handle_timer_create(state)};
	case kSysTimerDestroy:             return {true, handle_timer_destroy(state)};
	case kSysTimerGetInformation:      return {true, handle_timer_get_information(state)};
	case kSysTimerStart:               return {true, handle_timer_start(state)};
	case kSysTimerStop:                return {true, handle_timer_stop(state)};
	case kSysTimerConnectEventQueue:   return {true, handle_timer_connect_event_queue(state)};
	case kSysTimerDisconnectEventQueue: return {true, handle_timer_disconnect_event_queue(state)};
	case kSysTimerUsleep:              return {true, handle_timer_usleep(state)};
	case kSysTimerSleep:               return {true, handle_timer_sleep(state)};
	case kSysInterruptTagCreate:       return {true, handle_interrupt_tag_create(state)};
	case kSysInterruptTagDestroy:      return {true, handle_interrupt_tag_destroy(state)};
	case kSysInterruptThreadEstablish: return {true, handle_interrupt_thread_establish(state)};
	case kSysInterruptThreadEoi:       return {true, handle_interrupt_thread_eoi(state)};
	case kSysInterruptThreadDisestablish: return {true, handle_interrupt_thread_disestablish(state)};
	case kSysRawSpuCreateInterruptTag: return {true, handle_raw_spu_create_interrupt_tag(state)};
	case kSysRawSpuSetIntMask: return {true, handle_raw_spu_set_int_mask(state)};
	case kSysRawSpuGetIntMask: return {true, handle_raw_spu_get_int_mask(state)};
	case kSysRawSpuSetIntStat: return {true, handle_raw_spu_set_int_stat(state)};
	case kSysRawSpuGetIntStat: return {true, handle_raw_spu_get_int_stat(state)};
	case kSysRawSpuCreate: return {true, handle_raw_spu_create(state)};
	case kSysRawSpuDestroy: return {true, handle_raw_spu_destroy(state)};
	case kSysRawSpuReadPuintMb: return {true, handle_raw_spu_read_puint_mb(state)};
	case kSysSpuThreadSetArgument: return {true, handle_spu_thread_set_argument(state)};
	case kSysSpuThreadGroupStartOnExit: return {true, handle_spu_thread_group_start_on_exit(state)};
	case kSysSpu168: return {true, handle_spu_unsupported(state)};
	case kSysSpuInitialize: return {true, handle_spu_initialize(state)};
	case kSysRawSpuSetSpuCfg: return {true, handle_raw_spu_set_spu_cfg(state)};
	case kSysRawSpuGetSpuCfg: return {true, handle_raw_spu_get_spu_cfg(state)};
	case kSysIsolatedSpuCreateInterruptTag: return {true, handle_isolated_spu_create_interrupt_tag(state)};
	case kSysIsolatedSpuSetIntMask: return {true, handle_isolated_spu_set_int_mask(state)};
	case kSysIsolatedSpuGetIntMask: return {true, handle_isolated_spu_get_int_mask(state)};
	case kSysIsolatedSpuSetIntStat: return {true, handle_isolated_spu_set_int_stat(state)};
	case kSysIsolatedSpuGetIntStat: return {true, handle_isolated_spu_get_int_stat(state)};
	case kSysIsolatedSpuReadPuintMb: return {true, handle_isolated_spu_read_puint_mb(state)};
	case kSysVmMemoryMap:               return {true, handle_vm_memory_map(state)};
	case kSysVmUnmap:                   return {true, handle_vm_unmap(state)};
	case kSysVmAppendMemory:            return {true, handle_vm_append_memory(state)};
	case kSysVmReturnMemory:            return {true, handle_vm_return_memory(state)};
	case kSysVmLock:                    return {true, handle_vm_lock(state)};
	case kSysVmUnlock:                  return {true, handle_vm_unlock(state)};
	case kSysVmTouch:                   return {true, handle_vm_touch(state)};
	case kSysVmFlush:                   return {true, handle_vm_flush(state)};
	case kSysVmInvalidate:              return {true, handle_vm_invalidate(state)};
	case kSysVmStore:                   return {true, handle_vm_store(state)};
	case kSysVmSync:                    return {true, handle_vm_sync(state)};
	case kSysVmTest:                    return {true, handle_vm_test(state)};
	case kSysVmGetStatistics:           return {true, handle_vm_get_statistics(state)};
	case kSysVmMemoryMapDifferent:      return {true, handle_vm_memory_map_different(state)};
	case kSysTimeGetCurrentTime:       return {true, syscall_time_get_current_time(*this, state)};
	case kSysTimeGetTimebaseFrequency: return {true, syscall_time_get_timebase_frequency(*this, state)};
	case kSysTtyRead:                  return {true, syscall_tty_read(*this, state)};
	case kSysTtyWrite:                 return {true, syscall_tty_write(*this, state)};
	default:                           return {};
	}
}

// ---- thread subsystem (slice B: virtual PPU threads + scheduler) ---------

s32 PpuKernel::find_thread(u32 id) const
{
	for (std::size_t i = 0; i < threads_.size(); i++)
	{
		if (threads_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_mutex(u32 id) const
{
	for (std::size_t i = 0; i < mutexes_.size(); i++)
	{
		if (mutexes_[i].alive && mutexes_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_cond(u32 id) const
{
	for (std::size_t i = 0; i < conds_.size(); i++)
	{
		if (conds_[i].alive && conds_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_sem(u32 id) const
{
	for (std::size_t i = 0; i < semaphores_.size(); i++)
	{
		if (semaphores_[i].alive && semaphores_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_rwlock(u32 id) const
{
	for (std::size_t i = 0; i < rwlocks_.size(); i++)
	{
		if (rwlocks_[i].alive && rwlocks_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_event_queue(u32 id) const
{
	for (std::size_t i = 0; i < event_queues_.size(); i++)
	{
		if (event_queues_[i].alive && event_queues_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_event_port(u32 id) const
{
	for (std::size_t i = 0; i < event_ports_.size(); i++)
	{
		if (event_ports_[i].alive && event_ports_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_mmap_area(u32 addr) const
{
	for (std::size_t i = 0; i < mmap_areas_.size(); i++)
	{
		if (mmap_areas_[i].alive && mmap_areas_[i].addr == addr)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_mmap_area_cover(u32 addr) const
{
	for (std::size_t i = 0; i < mmap_areas_.size(); i++)
	{
		const KernelMmapArea& a = mmap_areas_[i];
		if (a.alive && addr >= a.addr &&
		    addr < static_cast<u64>(a.addr) + a.size)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_mmap_shm(u32 id) const
{
	for (std::size_t i = 0; i < mmap_shms_.size(); i++)
	{
		if (mmap_shms_[i].alive && mmap_shms_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_event_flag(u32 id) const
{
	for (std::size_t i = 0; i < event_flags_.size(); i++)
	{
		if (event_flags_[i].alive && event_flags_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_lwmutex(u32 id) const
{
	for (std::size_t i = 0; i < lwmutexes_.size(); i++)
	{
		if (lwmutexes_[i].alive && lwmutexes_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_lwcond(u32 id) const
{
	for (std::size_t i = 0; i < lwconds_.size(); i++)
	{
		if (lwconds_[i].alive && lwconds_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_timer(u32 id) const
{
	for (std::size_t i = 0; i < timers_.size(); i++)
	{
		if (timers_[i].alive && timers_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_int_tag(u32 id) const
{
	for (std::size_t i = 0; i < int_tags_.size(); i++)
	{
		if (int_tags_[i].alive && int_tags_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_int_serv(u32 id) const
{
	for (std::size_t i = 0; i < int_servs_.size(); i++)
	{
		if (int_servs_[i].alive && int_servs_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_raw_spu(u32 id) const
{
	for (std::size_t i = 0; i < spus_.size(); i++)
	{
		if (spus_[i].alive && spus_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

u32 PpuKernel::pick_next_ready()
{
	// `ready_` is a FIFO; scan it for the minimum effective priority (lower =
	// higher priority). Ties keep FIFO order because `best` only changes on a
	// strict improvement. A waiting thread ages toward the best ready priority,
	// so a busy high-priority thread cannot starve workers, while equal-priority
	// peers keep FIFO turns.
	u32 best_priority = threads_[ready_.front()].priority;
	for (const u32 idx : ready_)
	{
		best_priority = std::min(best_priority, threads_[idx].priority);
	}
	u32 best = ready_.front();
	u32 best_effective = threads_[best].priority -
	                     std::min(threads_[best].ready_age,
	                              threads_[best].priority - best_priority);
	for (const u32 idx : ready_)
	{
		const u32 effective =
		    threads_[idx].priority -
		    std::min(threads_[idx].ready_age, threads_[idx].priority - best_priority);
		if (effective < best_effective)
		{
			best = idx;
			best_effective = effective;
		}
	}
	return best;
}

void PpuKernel::rotate_current()
{
	// Move the running thread to the back of the (equal-priority) FIFO so a
	// cooperative yield / quantum expiry lets peers take a turn.
	const auto it = std::find(ready_.begin(), ready_.end(), current_);
	if (it != ready_.end())
	{
		ready_.erase(it);
		ready_.push_back(current_);
	}
}

void PpuKernel::remove_current_from_ready()
{
	const auto it = std::find(ready_.begin(), ready_.end(), current_);
	if (it != ready_.end())
	{
		ready_.erase(it);
	}
}

void PpuKernel::complete_joins(u32 exited_idx)
{
	// Thread `exited_idx` just finished: write its exit value into every
	// blocked joiner's guest out-pointer and make those joiners runnable.
	PpuVirtualThread& target = threads_[exited_idx];
	for (std::size_t j = 0; j < threads_.size(); j++)
	{
		PpuVirtualThread& joiner = threads_[j];
		if (j == exited_idx || !joiner.join_active || joiner.join_target != target.id)
		{
			continue;
		}
		if (!write_be_u64(joiner.ctx, joiner.join_value_ea,
		                  static_cast<u64>(static_cast<s64>(target.exit_value))))
		{
			joiner.ctx.gpr[3] = kCellEfault;
		}
		else
		{
			joiner.ctx.gpr[3] = kCellOk;
		}
		joiner.ctx.nia += 4;
		joiner.ctx.syscall = 0;
		joiner.ctx.halted = false;
		joiner.join_active = false;
		joiner.join_target = 0;
		joiner.join_value_ea = 0;
		ready_.push_back(static_cast<u32>(j));
	}
}

DispatchResult PpuKernel::handle_ppu_thread_create(ppu::PpuState& s)
{
	// sys_ppu_thread_create(u64* tid, entry, arg, prio, stacksize, flags, name)
	const u32 tid_out = static_cast<u32>(s.gpr[3]);
	const u64 entry = s.gpr[4];
	const u64 arg = s.gpr[5];
	const s32 prio = static_cast<s32>(static_cast<u32>(s.gpr[6]));
	const u32 stacksize = static_cast<u32>(s.gpr[7]);
	const u32 flags = static_cast<u32>(s.gpr[8]);
	const u64 name_ea = s.gpr[9];

	if (prio < static_cast<s32>(kThreadPriorityMin) || prio > static_cast<s32>(kThreadPriorityMax))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (stacksize < kMinStackSize || (stacksize & 0xf) != 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (!s.mem.valid(tid_out, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	// Name: bounded copy from guest memory (null, or up to 31 chars).
	std::array<char, 32> name{};
	if (name_ea != 0)
	{
		std::size_t n = 0;
		while (n + 1 < name.size())
		{
			const u32 ea = static_cast<u32>(name_ea + n);
			if (!s.mem.valid(ea, 1))
			{
				s.gpr[3] = kCellEfault;
				return DispatchResult::Continue;
			}
			const char c = static_cast<char>(s.mem.raw()[ea]);
			name[n++] = c;
			if (c == '\0')
			{
				break;
			}
		}
	}
	if (name[0] == '\0')
	{
		std::strncpy(name.data(), "unknown", name.size() - 1);
	}

	// Stack: bump-down allocator from the top of the 16 MiB guest region.
	const u64 base = stack_cur_ - stacksize;
	if (base < kStackRegionStart)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}

	// Friendly sys_ppu_thread_create allocates a per-thread TLS block before
	// entering LV2, mirroring rpcs3's ppu_alloc_tls(). The block belongs to the
	// creator (like param->tls in sys 52) and includes the static 0x7000-byte
	// window addressed at negative offsets from r13.
	u32 tls_block = 0;
	u32 tls_block_size = 0;
	u32 tls_tp_offset = 0;
	if (tls_mem_size_ != 0)
	{
		const u32 image_span = std::max(tls_mem_size_, kTlsStaticWindow);
		tls_tp_offset = kTlsSysAreaSize + image_span;
		tls_block_size = (tls_tp_offset + 15u) & ~15u;
		tls_block = alloc_mem(tls_block_size, 16, 0);
		if (tls_block == 0)
		{
			s.gpr[3] = kCellEnomem;
			return DispatchResult::Continue;
		}
		u8* p = s.mem.ptr(tls_block);
		std::memset(p, 0, tls_block_size);
		if (tls_seg_size_ != 0 && tls_seg_ea_ != 0 &&
		    s.mem.valid(tls_seg_ea_, tls_seg_size_))
		{
			std::memcpy(p + kTlsSysAreaSize, s.mem.ptr(tls_seg_ea_), tls_seg_size_);
		}
	}

	const u32 tid = next_tid_++;
	// Out-params are written into the caller's context *before* the table is
	// grown: `push_back` may reallocate `threads_` and invalidate `s`. The tid
	// is a u64 out-param (sys_ppu_thread_t), written big-endian like LV2.
	write_be_u64(s, tid_out, static_cast<u64>(tid));
	s.gpr[3] = kCellOk;

	PpuVirtualThread child{s.mem};
	child.id = tid;
	child.pid = current_pid();
	child.priority = static_cast<u32>(prio);
	child.joinable = (flags & kThreadJoinable) != 0;
	child.stack_base = base;
	child.stack_size = stacksize;
	child.name = name;
	// Entry ABI: r3 = thread arg, r1 = top of stack, LR = 0 (the thread must
	// call sys_ppu_thread_exit explicitly, like real LV2). `entry` names an
	// ELFv1 function descriptor; its second word is the thread's TOC.
	u64 entry_toc = 0;
	child.ctx.nia = resolve_entry_opd(s, entry, entry_toc);
	if (entry_toc != 0)
	{
		child.ctx.gpr[2] = entry_toc;
	}
	child.ctx.gpr[3] = arg;
	child.ctx.gpr[1] = base + stacksize;
	child.interrupt_entry = child.ctx.nia;
	child.interrupt_toc = child.ctx.gpr[2];
	child.interrupt_stack_top = child.ctx.gpr[1];
	if (tls_block != 0)
	{
		child.tls_ea = tls_block;
		child.tls_size = tls_block_size;
		child.tls_external = true;
		child.ctx.gpr[13] = static_cast<u64>(tls_block) + tls_tp_offset;
	}
	// Host attachments are properties of the machine, not of one thread: a
	// child must be able to reach the same far-jump table and the kernel that
	// services its syscalls. The scheduler refreshes `kernel` each quantum, but
	// `far_jumps` has no other source after the loader attaches it to the root
	// thread.
	child.ctx.far_jumps = s.far_jumps;
	child.ctx.kernel = s.kernel;

	const u32 idx = static_cast<u32>(threads_.size());
	threads_.push_back(std::move(child));
	ready_.push_back(idx);
	stack_cur_ = base;

	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_stop(ppu::PpuState& s)
{
	// sys_ppu_thread_stop(thread_id): ROOT-gated in rpcs3, which only checks
	// the thread exists and returns CELL_OK (the target is not actually
	// halted). CellForge has no permission model, so the root gate is elided;
	// the observable contract is ESRCH for an unknown id, OK otherwise.
	const s32 idx = find_thread(static_cast<u32>(s.gpr[3]));
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_restart(ppu::PpuState& s)
{
	// sys_ppu_thread_restart(): ROOT-gated in rpcs3 and a no-op that returns
	// CELL_OK unconditionally. Mirrored as-is (no permission model).
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_create_debug(ppu::PpuState& s)
{
	// _sys_ppu_thread_create(u64* tid, ppu_thread_param_t* param, arg, unk,
	// prio, stacksize, flags, name): the raw syscall behind the friendly
	// sys_ppu_thread_create (41). rpcs3 creates the thread *stopped*
	// (cpu_flag::stop); sys_ppu_thread_start (53) launches it. Arg layout
	// (guest): gpr[3]=tid_out, gpr[4]=param, gpr[5]=arg, gpr[6]=unk,
	// gpr[7]=prio, gpr[8]=stacksize, gpr[9]=flags, gpr[10]=name.
	const u32 tid_out = static_cast<u32>(s.gpr[3]);
	const u32 param_ea = static_cast<u32>(s.gpr[4]);
	const u64 arg = s.gpr[5];
	// gpr[6] (unk) is only passed on to the thread's ABI in rpcs3 (arg1); the
	// public path always supplies 0, and CellForge threads receive it in r4.
	const u64 unk = s.gpr[6];
	const s32 prio = static_cast<s32>(static_cast<u32>(s.gpr[7]));
	const u64 stack_size_raw = s.gpr[8];
	const u64 flags = s.gpr[9];
	const u64 name_ea = s.gpr[10];

	const u32 create_flags = static_cast<u32>(flags) &
	                         (kThreadCreateJoinable | kThreadCreateInterrupt);
	if (create_flags == (kThreadCreateJoinable | kThreadCreateInterrupt))
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	const bool interrupt_created = (create_flags & kThreadCreateInterrupt) != 0;

	// param / param->entry may not be null. Struct is {u64 entry; u32 tls}:
	// `tls`, when non-null, is the pre-built TLS pointer the runtime hands the
	// child (its r13 value, e.g. a block built by sys 60). The kernel presets
	// the child's r13 but records the area as external (never reclaimed by
	// sys 61), matching rpcs3's `param.tls` handling.
	if (param_ea == 0 || !s.mem.valid(param_ea, 12))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u64 entry = read_be_u64(s, param_ea);
	if (entry == 0)
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u64 tls = read_be_u32(s, param_ea + 8);

	if (prio < static_cast<s32>(kThreadPriorityMin) || prio > static_cast<s32>(kThreadPriorityMax))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	// Joinable + interrupt-only simultaneously is forbidden (rpcs3 EPERM).
	if ((flags & 3) == 3)
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}

	// stack_size: 0 and UINT64_MAX both rasterize to 4096, then round up to a
	// page (rpcs3 `utils::align`). Oversized values fail in the bump-down
	// allocator below (base < kStackRegionStart -> ENOMEM).
	u64 stack_size = 0;
	if (stack_size_raw == 0 || stack_size_raw == 0xffffffffffffffffull)
	{
		stack_size = kMinStackSize;
	}
	else
	{
		const u64 rem = stack_size_raw & 0xfffull;
		stack_size = rem == 0 ? stack_size_raw : stack_size_raw + (0x1000ull - rem); // may overflow
		if (stack_size < stack_size_raw)
		{
			stack_size = 0xffffffffffffffffull; // overflow -> clamped oversized
		}
	}
	if (stack_size > static_cast<u64>(kStackRegionEnd - kStackRegionStart))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}

	// Name: bounded copy from guest memory (null, or up to 31 chars), matching
	// handle_ppu_thread_create's reader.
	std::array<char, 32> name{};
	if (name_ea != 0)
	{
		std::size_t n = 0;
		while (n + 1 < name.size())
		{
			const u32 ea = static_cast<u32>(name_ea + n);
			if (!s.mem.valid(ea, 1))
			{
				s.gpr[3] = kCellEfault;
				return DispatchResult::Continue;
			}
			const char c = static_cast<char>(s.mem.raw()[ea]);
			name[n++] = c;
			if (c == '\0')
			{
				break;
			}
		}
	}
	if (name[0] == '\0')
	{
		std::strncpy(name.data(), "unknown", name.size() - 1);
	}

	const u64 base = stack_cur_ - stack_size;
	if (base < kStackRegionStart)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}

	const u32 tid = next_tid_++;

	// Out-param written before `push_back` (which may reallocate `threads_`
	// and invalidate `s`'s view; see handle_ppu_thread_create).
	if (tid_out == 0 || !s.mem.valid(tid_out, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u64(s, tid_out, static_cast<u64>(tid));
	s.gpr[3] = kCellOk;

	PpuVirtualThread child{s.mem};
	child.id = tid;
	child.pid = current_pid();
	child.priority = static_cast<u32>(prio);
	child.joinable = !interrupt_created && (create_flags & kThreadCreateJoinable) != 0;
	child.interrupt_created = interrupt_created;
	child.started = false; // created stopped; sys (53) sys_ppu_thread_start runs it
	child.stack_base = base;
	child.stack_size = static_cast<u32>(stack_size);
	child.name = name;
	child.ctx.gpr[3] = arg;
	child.ctx.gpr[4] = unk;
	child.ctx.gpr[1] = base + stack_size;
	u64 entry_toc = 0;
	child.ctx.nia = resolve_entry_opd(s, entry, entry_toc);
	if (entry_toc != 0)
	{
		child.ctx.gpr[2] = entry_toc;
	}
	child.interrupt_entry = child.ctx.nia;
	child.interrupt_toc = child.ctx.gpr[2];
	child.interrupt_stack_top = child.ctx.gpr[1];
	if (tls != 0)
	{
		// Pre-built TLS area from the creator: preset r13 at start, but mark
		// it foreign so sys 61 refuses to free it (initializing one's own area
		// via sys 60 is likewise refused: tls_ea is already set).
		child.ctx.gpr[13] = tls;
		child.tls_ea = static_cast<u32>(tls);
		child.tls_external = true;
	}
	child.ctx.far_jumps = s.far_jumps;
	child.ctx.kernel = s.kernel;
	if (interrupt_created)
	{
		copy_interrupt_state(child.interrupt_saved, child.ctx);
	}

	const u32 idx = static_cast<u32>(threads_.size());
	threads_.push_back(std::move(child));
	// Do NOT push to `ready_`: the thread is stopped until 53 starts it.
	stack_cur_ = base;

	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_start(ppu::PpuState& s)
{
	// sys_ppu_thread_start(thread_id): launches a thread created by 52. ESRCH
	// for an unknown id, EBUSY if already started (rpcs3
	// `state.test_and_reset(cpu_flag::stop)`), otherwise marked runnable and
	// queued onto the scheduler FIFO.
	const u32 tid = static_cast<u32>(s.gpr[3]);
	const s32 idx = find_thread(tid);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	PpuVirtualThread& th = threads_[static_cast<std::size_t>(idx)];
	if (th.started)
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	th.started = true;
	if (!th.interrupt_created)
	{
		ready_.push_back(static_cast<u32>(idx));
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_exit(ppu::PpuState& s)
{
	// sys_ppu_thread_exit(value): the value is delivered to joiners (and, for
	// the primary thread, becomes the process exit status). Before the thread
	// actually leaves, its atexit hooks (sys 54/55) are drained LIFO: inline
	// hooks run on this thread (re-entering here via a stack trampoline after
	// the hook returns), spawn hooks launch a fresh thread and the drain
	// continues without pausing.
	const s64 value = static_cast<s64>(s.gpr[3]);

	// First pass (the caller's real exit): stash the value so the drain's
	// re-entries (trampoline `sc`s carrying a hook's return value) keep it.
	{
		PpuVirtualThread& t = threads_[current_];
		if (!t.atexit_running)
		{
			t.atexit_running = true;
			t.atexit_exit_value = value;
		}
	}

	for (;;)
	{
		// Re-fetch every iteration: spawn hooks `push_back` into `threads_`,
		// which may reallocate and invalidate `s`/earlier references.
		PpuVirtualThread& t = threads_[current_];
		if (t.atexit_.empty())
		{
			t.exit_value = t.atexit_exit_value;
			t.exited = true;
			// A primary thread's exit terminates its process. The root process
			// (pid == pid_) ends the whole run; a spawned child marks its record
			// dead and just leaves the scheduler (the parent keeps running).
			if (t.primary)
			{
				const s32 st = static_cast<s32>(static_cast<u32>(t.exit_value));
				if (t.pid == pid_)
				{
					exit_code_ = st;
					return DispatchResult::ProcessExit;
				}
				mark_process_exited(t.pid, st);
			}
			complete_joins(current_);
			return DispatchResult::ThreadExit;
		}

		const PpuVirtualThread::AtexitEntry h = t.atexit_.back();
		t.atexit_.pop_back();

		if (h.spawn)
		{
			spawn_atexit_thread(t, h);
			continue;
		}

		if (arm_atexit_inline(t.ctx, h))
		{
			return DispatchResult::Continue;
		}
		// Unarmable hook (no usable stack): drop it and keep draining.
	}
}

DispatchResult PpuKernel::handle_ppu_thread_atexitspawn(ppu::PpuState& s)
{
	// sys_ppu_thread_atexitspawn(func_addr, arg, flags): registers a hook that
	// launches a dedicated thread calling func(arg) when the current thread
	// exits (rpcs3 atexit_spawn). Null func faults; a full table overflows.
	const u64 func = s.gpr[3];
	const u64 arg = s.gpr[4];
	const u32 flags = static_cast<u32>(s.gpr[5]);
	if (func == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	PpuVirtualThread& t = threads_[current_];
	if (t.atexit_.size() >= kMaxAtexitHandlers)
	{
		s.gpr[3] = kCellEagain;
		return DispatchResult::Continue;
	}
	t.atexit_.push_back({func, arg, flags, true});
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_atexitregister(ppu::PpuState& s)
{
	// sys_ppu_thread_atexitregister(func_addr, arg, flags): registers a hook
	// that runs func(arg) inline on the exiting thread (rpcs3 atexit_register).
	const u64 func = s.gpr[3];
	const u64 arg = s.gpr[4];
	const u32 flags = static_cast<u32>(s.gpr[5]);
	if (func == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	PpuVirtualThread& t = threads_[current_];
	if (t.atexit_.size() >= kMaxAtexitHandlers)
	{
		s.gpr[3] = kCellEagain;
		return DispatchResult::Continue;
	}
	t.atexit_.push_back({func, arg, flags, false});
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_atexitunregister(ppu::PpuState& s)
{
	// sys_ppu_thread_atexitunregister(func_addr, flags): forgets every hook
	// whose function and flags match (spawn or inline, arg irrelevant).
	const u64 func = s.gpr[3];
	const u32 flags = static_cast<u32>(s.gpr[4]);
	PpuVirtualThread& t = threads_[current_];
	std::erase_if(t.atexit_, [func, flags](const PpuVirtualThread::AtexitEntry& e)
	{
		return e.func == func && e.flags == flags;
	});
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_initialize_tls(ppu::PpuState& s)
{
	// sys_ppu_thread_initialize_tls(segment_addr, tls_addr): old-SDK one-shot
	// TLS setup for the calling thread. The loader registered the process TLS
	// image via set_process_tls; this call hands `segment_addr`, which usually
	// holds the `.tbss`-stripped first-instance image. A block
	//
	//     [ 0x30 zeroed system area | seg_size image bytes | zeroed BSS ]
	//
	// (16-aligned, sized from the mem size) is carved from the user heap, r13
	// points at the image (block + 0x30), and `*tls_addr` holds the block base
	// that sys_ppu_thread_destroy_tls later frees. A thread may initialize
	// only once: further calls return CELL_EAGAIN (old rpcs3 was a no-op).
	//
	// Errors: no registered TLS image -> CELL_EINVAL, null segment -> EINVAL,
	// bad segment out of range -> CELL_EFAULT, bad out-param -> CELL_EFAULT,
	// heap exhaustion -> CELL_ENOMEM.
	const u32 seg_ea = static_cast<u32>(s.gpr[3]);
	const u32 out_ea = static_cast<u32>(s.gpr[4]);

	if (tls_mem_size_ == 0 || seg_ea == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (out_ea == 0 || !s.mem.valid(out_ea, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	PpuVirtualThread& t = threads_[current_];
	if (t.tls_ea != 0)
	{
		s.gpr[3] = kCellEagain;
		return DispatchResult::Continue;
	}

	const u32 block_size = (tls_mem_size_ + kTlsSysAreaSize + 15u) & ~15u;
	const u32 block = alloc_mem(block_size, 16, 0);
	if (block == 0)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}

	u8* p = s.mem.ptr(block);
	std::memset(p, 0, block_size);
	if (tls_seg_size_ != 0)
	{
		if (!s.mem.valid(seg_ea, tls_seg_size_))
		{
			release_mem(block);
			s.gpr[3] = kCellEfault;
			return DispatchResult::Continue;
		}
		std::memcpy(p + kTlsSysAreaSize, s.mem.ptr(seg_ea), tls_seg_size_);
	}

	t.tls_ea = block;
	t.tls_size = block_size;
	write_be_u64(s, out_ea, block);
	s.gpr[13] = static_cast<u64>(block) + kTlsSysAreaSize;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_destroy_tls(ppu::PpuState& s)
{
	// sys_ppu_thread_destroy_tls(tls_addr): releases the block base handed out
	// by sys_ppu_thread_initialize_tls (the out-param, not r13). Only the
	// owning thread may free its own area: a null or foreign address (that is,
	// any call without a live, matching block) is CELL_EINVAL, since real lv2
	// ties one TLS area to its thread. TLS presets from _sys_ppu_thread_create
	// (tls_external) belong to the creator and are never freed here. On success
	// the area and r13 reset so a later initialize allocates a fresh block.
	const u32 block = static_cast<u32>(s.gpr[3]);
	PpuVirtualThread& t = threads_[current_];
	if (block == 0 || t.tls_external || t.tls_ea != block)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	release_mem(block);
	t.tls_ea = 0;
	t.tls_size = 0;
	s.gpr[13] = 0;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

bool PpuKernel::arm_atexit_inline(ppu::PpuState& c, const PpuVirtualThread::AtexitEntry& h)
{
	// Plant a 2-word return trampoline at the top of the exiting thread's
	// stack and call h.func(h.arg) the way a caller would (r3 = arg, LR =
	// trampoline): the hook's `blr` lands on
	//     li r11, CBT_EXIT ; sc
	// whose dispatch brings the drain loop in handle_ppu_thread_exit back for
	// the next hook. The trampoline lives at (unchanged) `sp`, so a hook's own
	// frame (allocated below `sp`) cannot clobber it. The run loop resumes a
	// Continue result 4 past `nia` (skipping the serviced `sc`), so park the
	// entry 4 below the hook.
	const u32 sp = static_cast<u32>(c.gpr[1]);
	if ((sp & 3u) != 0 || !c.mem.valid(sp, 8))
	{
		return false;
	}
	write_be_u32(c, sp,     (14u << 26) | (11u << 21) | static_cast<u32>(kSysPpuThreadExit));
	write_be_u32(c, sp + 4, 17u << 26);
	c.gpr[3] = h.arg;
	c.lr = static_cast<u64>(sp);
	c.nia = h.func - 4;
	c.halted = false;
	return true;
}

void PpuKernel::spawn_atexit_thread(const PpuVirtualThread& parent, const PpuVirtualThread::AtexitEntry& h)
{
	// Launch the hook's dedicated thread: a fixed-size stack slice from the
	// bump-down allocator, the parent's priority, not joinable, already
	// runnable. Out of stack, the hook is dropped (best-effort cleanup that
	// must never fail the exiting thread).
	const u64 base = stack_cur_ - kAtexitSpawnStackSize;
	if (base < kStackRegionStart)
	{
		return;
	}
	PpuVirtualThread child{parent.ctx.mem};
	child.id = next_tid_++;
	child.priority = parent.priority;
	child.started = true;
	child.stack_base = base;
	child.stack_size = kAtexitSpawnStackSize;
	std::strncpy(child.name.data(), "atexit", child.name.size());
	child.ctx.gpr[3] = h.arg;
	child.ctx.gpr[1] = base + kAtexitSpawnStackSize;
	child.ctx.nia = h.func;
	const u32 idx = static_cast<u32>(threads_.size());
	threads_.push_back(std::move(child));
	ready_.push_back(idx);
	stack_cur_ = base;
}

DispatchResult PpuKernel::handle_ppu_thread_yield(ppu::PpuState& s)
{
	s.gpr[3] = kCellOk;
	return DispatchResult::ThreadYield;
}

DispatchResult PpuKernel::handle_ppu_thread_detach(ppu::PpuState& s)
{
	// sys_ppu_thread_detach(id): makes the thread non-joinable.
	const s32 idx = find_thread(static_cast<u32>(s.gpr[3]));
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	threads_[static_cast<std::size_t>(idx)].joinable = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_join(ppu::PpuState& s)
{
	// sys_ppu_thread_join(id, u64* value): blocks until the target exits.
	const u32 tid = static_cast<u32>(s.gpr[3]);
	const u32 value_ea = static_cast<u32>(s.gpr[4]);

	const s32 idx = find_thread(tid);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (tid == threads_[current_].id)
	{
		s.gpr[3] = kCellEdeadlk;
		return DispatchResult::Continue;
	}
	const PpuVirtualThread& target = threads_[static_cast<std::size_t>(idx)];
	if (!target.joinable)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (target.exited)
	{
		if (value_ea != 0 && !write_be_u64(s, value_ea, static_cast<u64>(static_cast<s64>(target.exit_value))))
		{
			s.gpr[3] = kCellEfault;
		}
		else
		{
			s.gpr[3] = kCellOk;
		}
		return DispatchResult::Continue;
	}

	// Target still running: block the joiner until it exits.
	threads_[current_].join_active = true;
	threads_[current_].join_target = tid;
	threads_[current_].join_value_ea = value_ea;
	return DispatchResult::Blocked;
}

// ---- mutex / cond servers (slice C: LV2 sync primitives) ------------------
//
// Cooperative single-core model, mirroring rpcs3's lv2_mutex/lv2_cond
// handoff: waiters queue on the object that owns them; a release transfers
// ownership to (and wakes) the next waiter; cond waiters released by
// sys_cond_wait are re-queued on the associated mutex on signal, exactly one
// finally owning it.

u32 PpuKernel::sync_try_lock(u32 mi, u32 t_idx)
{
	KernelMutex& m = mutexes_[mi];
	if (!m.owned)
	{
		m.owned = true;
		m.owner = t_idx;
		m.lock_count = 1;
		return kCellOk;
	}
	if (m.owner == t_idx)
	{
		if (m.recursive)
		{
			m.lock_count++;
			return kCellOk;
		}
		return kCellEdeadlk;
	}
	return kCellEbusy;
}

void PpuKernel::wake_thread(u32 idx)
{
	// Resume a (sync-)blocked thread at the sc word it halted on. A far jump
	// that parked the thread already positioned `nia` at the continuation.
	PpuVirtualThread& t = threads_[idx];
	t.ctx.gpr[3] = kCellOk;
	if (!t.resume_no_advance)
	{
		t.ctx.nia += 4;
	}
	t.resume_no_advance = false;
	t.ctx.blocked = false;
	t.ctx.syscall = 0;
	t.ctx.halted = false;
	++performance_.sync_wakes;
	ready_.push_back(idx);
}

void PpuKernel::lwmutex_guest_update(ppu::PpuState& s, const KernelLwmutex& m,
                                    u32 owner_tid)
{
	// PRX-created lwmutexes expose their owner/recursive depth in guest memory;
	// the guest fast path and diagnostics read that block directly.
	if (m.control_ea == 0 || !s.mem.valid(m.control_ea, 0x14))
	{
		return;
	}
	write_be_u32(s, m.control_ea + 0x00, owner_tid);
	write_be_u32(s, m.control_ea + 0x0c, m.recursive_count);
}

void PpuKernel::wake_due_sleepers()
{
	for (u32 i = 0; i < threads_.size(); i++)
	{
		PpuVirtualThread& t = threads_[i];
		if (!t.sleeping || t.sleep_until_ns > guest_time_ns_)
		{
			continue;
		}
		t.sleeping = false;
		t.sleep_until_ns = 0;
		++performance_.sync_sleep_wakes;
		wake_thread(i);
	}
}

void PpuKernel::handoff_cond_waiter(u32 cond_i, u32 w)
{
	// A signaled cond waiter re-competes for the associated mutex: own it
	// immediately if free, otherwise queue behind existing mutex waiters.
	KernelMutex& m = mutexes_[find_mutex(conds_[cond_i].mutex_id)];
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr,
		             "cond_handoff cond=%u waiter=%u owned=%u owner=%u count=%u mwait=%zu\n",
		             conds_[cond_i].id, w, m.owned ? 1u : 0u,
		             static_cast<u32>(m.owner), m.lock_count, m.waiters.size());
	}
	if (!m.owned)
	{
		m.owned = true;
		m.owner = w;
		m.lock_count = threads_[w].reacquire_locks != 0 ? threads_[w].reacquire_locks : 1;
		threads_[w].reacquire_locks = 0;
		wake_thread(w);
		return;
	}
	m.waiters.push_back(w);
}

void PpuKernel::release_mutex(u32 mi)
{
	// The current owner drops one hold; the final hold either transfers to the
	// next mutex waiter (which resumes as the new owner) or frees the mutex.
	KernelMutex& m = mutexes_[mi];
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr,
		             "mutex_release id=%u owner=%u count=%u mwait=%zu thread=%u\n",
		             m.id, static_cast<u32>(m.owner), m.lock_count,
		             m.waiters.size(), current_);
	}
	if (m.lock_count > 1)
	{
		m.lock_count--;
		return;
	}
	if (!m.waiters.empty())
	{
		const u32 w = m.waiters.front();
		m.waiters.erase(m.waiters.begin());
		m.owner = w;
		m.lock_count = threads_[w].reacquire_locks != 0 ? threads_[w].reacquire_locks : 1;
		threads_[w].reacquire_locks = 0;
		wake_thread(w);
		return;
	}
	m.owned = false;
	m.lock_count = 0;
}

DispatchResult PpuKernel::handle_mutex_create(ppu::PpuState& s)
{
	// sys_mutex_create(u32* mutex_id, sys_mutex_attribute_t* attr)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[4]);
	if (id_ptr == 0 || attr_ptr == 0 || !s.mem.valid(id_ptr, 4) || !s.mem.valid(attr_ptr, 16))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	const u32 protocol = read_be_u32(s, attr_ptr);      // +0
	const u32 recursive = read_be_u32(s, attr_ptr + 4); // +4
	if (protocol < kSyncProtocolFifo || protocol > kSyncProtocolPriorityInherit)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (recursive != kSyncNotRecursive && recursive != kSyncRecursive)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelMutex m;
	m.alive = true;
	m.id = next_sync_id_++;
	m.recursive = (recursive == kSyncRecursive);

	// Out-param, then grow (push_back may reallocate `mutexes_`).
	write_be_u32(s, id_ptr, m.id);
	s.gpr[3] = kCellOk;
	mutexes_.push_back(std::move(m));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mutex_destroy(ppu::PpuState& s)
{
	const s32 i = find_mutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelMutex& m = mutexes_[static_cast<std::size_t>(i)];
	if (m.owned)
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	if (m.cond_count > 0)
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	m.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mutex_lock(ppu::PpuState& s)
{
	// sys_mutex_lock(id, timeout): timeout is accepted but not honored (no RTC
	// driver yet); the call blocks indefinitely like timeout == 0.
	const s32 i = find_mutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 rc = sync_try_lock(static_cast<u32>(i), current_);
	if (rc != kCellEbusy)
	{
		s.gpr[3] = rc;
		return DispatchResult::Continue;
	}
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr, "mutex_lock_block id=%u thread=%u owner=%u count=%u\n",
		             mutexes_[static_cast<std::size_t>(i)].id, current_,
		             static_cast<u32>(mutexes_[static_cast<std::size_t>(i)].owner),
		             mutexes_[static_cast<std::size_t>(i)].lock_count);
	}
	mutexes_[static_cast<std::size_t>(i)].waiters.push_back(current_);
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_mutex_trylock(ppu::PpuState& s)
{
	const s32 i = find_mutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	s.gpr[3] = sync_try_lock(static_cast<u32>(i), current_);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mutex_unlock(ppu::PpuState& s)
{
	const s32 i = find_mutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelMutex& m = mutexes_[static_cast<std::size_t>(i)];
	if (!m.owned || m.owner != current_)
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	release_mutex(static_cast<u32>(i));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_cond_create(ppu::PpuState& s)
{
	// sys_cond_create(u32* cond_id, u32 mutex_id, sys_cond_attribute_t* attr)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const u32 mutex_id = static_cast<u32>(s.gpr[4]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[5]);
	if (id_ptr == 0 || attr_ptr == 0 || !s.mem.valid(id_ptr, 4) || !s.mem.valid(attr_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (find_mutex(mutex_id) < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}

	KernelCond c;
	c.alive = true;
	c.id = next_sync_id_++;
	c.mutex_id = mutex_id;

	write_be_u32(s, id_ptr, c.id);
	s.gpr[3] = kCellOk;
	mutexes_[static_cast<std::size_t>(find_mutex(mutex_id))].cond_count++;
	conds_.push_back(std::move(c));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_cond_destroy(ppu::PpuState& s)
{
	const s32 i = find_cond(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelCond& c = conds_[static_cast<std::size_t>(i)];
	if (!c.waiters.empty())
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	mutexes_[static_cast<std::size_t>(find_mutex(c.mutex_id))].cond_count--;
	c.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_cond_wait(ppu::PpuState& s)
{
	// sys_cond_wait(cond_id, timeout): the caller must hold the associated
	// mutex. It is released (handed to the next mutex waiter if any) while the
	// caller sleeps; a signal re-queues it on the mutex, ownership returning
	// when the mutex next frees.
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr, "cond_wait id=%u thread=%u lr=0x%08x\n",
		             static_cast<u32>(s.gpr[3]), current_,
		             static_cast<u32>(s.lr));
	}
	const s32 ci = find_cond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 mi = static_cast<u32>(find_mutex(conds_[static_cast<std::size_t>(ci)].mutex_id));
	KernelMutex& m = mutexes_[mi];
	if (!m.owned || m.owner != current_)
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}

	conds_[static_cast<std::size_t>(ci)].waiters.push_back(current_);
	threads_[current_].reacquire_locks = m.lock_count;

	// Full release of the mutex (recursive depth saved on the waiter above).
	if (!m.waiters.empty())
	{
		const u32 w = m.waiters.front();
		m.waiters.erase(m.waiters.begin());
		m.owner = w;
		m.lock_count = threads_[w].reacquire_locks != 0 ? threads_[w].reacquire_locks : 1;
		threads_[w].reacquire_locks = 0;
		wake_thread(w);
	}
	else
	{
		m.owned = false;
		m.lock_count = 0;
	}
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_cond_signal(ppu::PpuState& s)
{
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr, "cond_signal id=%u thread=%u lr=0x%08x\n",
		             static_cast<u32>(s.gpr[3]), current_,
		             static_cast<u32>(s.lr));
	}
	const s32 ci = find_cond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelCond& c = conds_[static_cast<std::size_t>(ci)];
	if (!c.waiters.empty())
	{
		const u32 w = c.waiters.front();
		c.waiters.erase(c.waiters.begin());
		handoff_cond_waiter(static_cast<u32>(ci), w);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_cond_signal_all(ppu::PpuState& s)
{
	const s32 ci = find_cond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelCond& c = conds_[static_cast<std::size_t>(ci)];
	while (!c.waiters.empty())
	{
		const u32 w = c.waiters.front();
		c.waiters.erase(c.waiters.begin());
		handoff_cond_waiter(static_cast<u32>(ci), w);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_cond_signal_to(ppu::PpuState& s)
{
	const s32 ci = find_cond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 tid = static_cast<u32>(s.gpr[4]);
	if (find_thread(tid) < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}

	KernelCond& c = conds_[static_cast<std::size_t>(ci)];
	std::size_t found = c.waiters.size();
	for (std::size_t k = 0; k < c.waiters.size(); k++)
	{
		if (threads_[c.waiters[k]].id == tid)
		{
			found = k;
			break;
		}
	}
	if (found == c.waiters.size())
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	const u32 w = c.waiters[found];
	c.waiters.erase(c.waiters.begin() + static_cast<std::ptrdiff_t>(found));
	handoff_cond_waiter(static_cast<u32>(ci), w);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_semaphore_create(ppu::PpuState& s)
{
	// sys_semaphore_create(u32* sem_id, sys_semaphore_attribute_t* attr,
	//                      s32 initial_val, s32 max_val)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[4]);
	const s32 initial_val = static_cast<s32>(s.gpr[5]);
	const s32 max_val = static_cast<s32>(s.gpr[6]);
	if (id_ptr == 0 || attr_ptr == 0 || !s.mem.valid(id_ptr, 4) || !s.mem.valid(attr_ptr, 16))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	if (max_val <= 0 || initial_val < 0 || initial_val > max_val)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	const u32 protocol = read_be_u32(s, attr_ptr); // +0
	if (protocol != kSyncProtocolFifo && protocol != kSyncProtocolPriority)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelSem sem;
	sem.alive = true;
	sem.id = next_sync_id_++;
	sem.count = initial_val;
	sem.max = max_val;
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr, "sem_create id=%u thread=%u init=%d max=%d lr=0x%08x\n",
		             sem.id, current_, initial_val, max_val,
		             static_cast<u32>(s.lr));
	}

	// Out-param, then grow (push_back may reallocate `semaphores_`).
	write_be_u32(s, id_ptr, sem.id);
	s.gpr[3] = kCellOk;
	semaphores_.push_back(std::move(sem));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_semaphore_destroy(ppu::PpuState& s)
{
	const s32 i = find_sem(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSem& sem = semaphores_[static_cast<std::size_t>(i)];
	if (!sem.waiters.empty())
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	sem.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_semaphore_wait(ppu::PpuState& s)
{
	// sys_semaphore_wait(id, timeout): timeout is accepted but not honored (no
	// RTC driver yet); the call blocks indefinitely like timeout == 0.
	const s32 i = find_sem(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSem& sem = semaphores_[static_cast<std::size_t>(i)];
	if (sem.count > 0)
	{
		sem.count--;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	sem.waiters.push_back(current_);
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_semaphore_trywait(ppu::PpuState& s)
{
	const s32 i = find_sem(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSem& sem = semaphores_[static_cast<std::size_t>(i)];
	if (sem.count > 0)
	{
		sem.count--;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEbusy;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_semaphore_post(ppu::PpuState& s)
{
	// sys_semaphore_post(id, count): each post token either wakes one waiter
	// (FIFO) or adds to the available count. Overflow beyond `max` is EBUSY.
	if (std::getenv("CELLFORGE_TRACE_SYNC") != nullptr)
	{
		std::fprintf(stderr, "sem_post id=%u count=%u lr=0x%08x\n",
		             static_cast<u32>(s.gpr[3]), static_cast<u32>(s.gpr[4]),
		             static_cast<u32>(s.lr));
	}
	const s32 i = find_sem(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const s32 count = static_cast<s32>(s.gpr[4]);
	if (count <= 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelSem& sem = semaphores_[static_cast<std::size_t>(i)];
	const u32 woke = static_cast<u32>(std::min<s32>(count, static_cast<s32>(sem.waiters.size())));
	const u32 remain = static_cast<u32>(count) - woke;
	if (static_cast<u32>(sem.count) + remain > static_cast<u32>(sem.max))
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}

	for (u32 n = 0; n < woke; n++)
	{
		const u32 w = sem.waiters.front();
		sem.waiters.erase(sem.waiters.begin());
		wake_thread(w);
	}
	sem.count += static_cast<s32>(remain);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_semaphore_get_value(ppu::PpuState& s)
{
	// sys_semaphore_get_value(id, s32* value): writes the current token count.
	const s32 i = find_sem(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 value_ptr = static_cast<u32>(s.gpr[4]);
	if (value_ptr == 0 || !s.mem.valid(value_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u32(s, value_ptr, static_cast<u32>(semaphores_[static_cast<std::size_t>(i)].count));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_rwlock_create(ppu::PpuState& s)
{
	// sys_rwlock_create(u32* rw_lock_id, sys_rwlock_attribute_t* attr)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[4]);
	if (id_ptr == 0 || attr_ptr == 0 || !s.mem.valid(id_ptr, 4) || !s.mem.valid(attr_ptr, 16))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	const u32 protocol = read_be_u32(s, attr_ptr); // +0
	if (protocol != kSyncProtocolFifo && protocol != kSyncProtocolPriority)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelRwlock rw;
	rw.alive = true;
	rw.id = next_sync_id_++;

	// Out-param, then grow (push_back may reallocate `rwlocks_`).
	write_be_u32(s, id_ptr, rw.id);
	s.gpr[3] = kCellOk;
	rwlocks_.push_back(std::move(rw));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_rwlock_destroy(ppu::PpuState& s)
{
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (rw.wheld || rw.readers > 0 || !rw.wq.empty() || !rw.rq.empty())
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	rw.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_rwlock_rlock(ppu::PpuState& s)
{
	// sys_rwlock_rlock(id, timeout): shares with other readers while no writer
	// holds or awaits the lock; otherwise blocks in `rq` (writer preference).
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (!rw.wheld && rw.wq.empty())
	{
		rw.readers++;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	rw.rq.push_back(current_);
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_rwlock_tryrlock(ppu::PpuState& s)
{
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (!rw.wheld && rw.wq.empty())
	{
		rw.readers++;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEbusy;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_rwlock_runlock(ppu::PpuState& s)
{
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (rw.readers == 0)
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	rw.readers--;
	if (rw.readers == 0 && !rw.wq.empty())
	{
		// Last reader out: hand the lock to the first queued writer.
		const u32 w = rw.wq.front();
		rw.wq.erase(rw.wq.begin());
		rw.wheld = true;
		rw.wowner = threads_[w].id;
		wake_thread(w);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_rwlock_wlock(ppu::PpuState& s)
{
	// sys_rwlock_wlock(id, timeout): exclusive; re-locking while owning is
	// CELL_EDEADLK, otherwise block in `wq` until the lock is handed over.
	const u32 cur_id = threads_[current_].id;
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (!rw.wheld && rw.readers == 0)
	{
		rw.wheld = true;
		rw.wowner = cur_id;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (rw.wheld && rw.wowner == cur_id)
	{
		s.gpr[3] = kCellEdeadlk;
		return DispatchResult::Continue;
	}
	rw.wq.push_back(current_);
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_rwlock_trywlock(ppu::PpuState& s)
{
	const u32 cur_id = threads_[current_].id;
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (!rw.wheld && rw.readers == 0)
	{
		rw.wheld = true;
		rw.wowner = cur_id;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (rw.wheld && rw.wowner == cur_id)
	{
		s.gpr[3] = kCellEdeadlk;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEbusy;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_rwlock_wunlock(ppu::PpuState& s)
{
	// sys_rwlock_wunlock(id): only the writer owner may unlock. The freed lock
	// is handed to the first queued writer, or granted to all queued readers,
	// or left free.
	const u32 cur_id = threads_[current_].id;
	const s32 i = find_rwlock(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelRwlock& rw = rwlocks_[static_cast<std::size_t>(i)];
	if (!rw.wheld || rw.wowner != cur_id)
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	rw.wheld = false;
	if (!rw.wq.empty())
	{
		const u32 w = rw.wq.front();
		rw.wq.erase(rw.wq.begin());
		rw.wheld = true;
		rw.wowner = threads_[w].id;
		wake_thread(w);
	}
	else if (!rw.rq.empty())
	{
		// Grant the read lock to every queued reader at once.
		for (const u32 r : rw.rq)
		{
			wake_thread(r);
		}
		rw.readers = static_cast<s32>(rw.rq.size());
		rw.rq.clear();
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- event subsystem (slice F: event queues + event ports) ----------------

DispatchResult PpuKernel::handle_event_queue_create(ppu::PpuState& s)
{
	// sys_event_queue_create(u32* equeue_id, sys_event_queue_attribute_t* attr,
	//                        u64 ipc_key, s32 size)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[4]);
	const u64 ipc_key = s.gpr[5];
	const s32 size = static_cast<s32>(s.gpr[6]);
	if (id_ptr == 0 || attr_ptr == 0 || !s.mem.valid(id_ptr, 4) || !s.mem.valid(attr_ptr, 16))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (size <= 0 || size > 127)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	const u32 protocol = read_be_u32(s, attr_ptr);     // +0
	const u32 type = read_be_u32(s, attr_ptr + 4);     // +4
	if (protocol != kSyncProtocolFifo && protocol != kSyncProtocolPriority)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (type != kEventQueuePpu && type != kEventQueueSpu)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (ipc_key != 0 && find_event_queue_by_key(ipc_key) != 0)
	{
		s.gpr[3] = kCellEexist;
		return DispatchResult::Continue;
	}

	KernelEventQueue q;
	q.alive = true;
	q.id = next_sync_id_++;
	q.protocol = protocol;
	q.type = type;
	q.size = static_cast<u32>(size);
	q.name = read_be_u64(s, attr_ptr + 8); // name_u64
	q.ipc_key = ipc_key;

	// Out-param, then grow (push_back may reallocate `event_queues_`).
	write_be_u32(s, id_ptr, q.id);
	s.gpr[3] = kCellOk;
	event_queues_.push_back(std::move(q));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_queue_destroy(ppu::PpuState& s)
{
	// sys_event_queue_destroy(id, mode): mode 0 is EBUSY while receivers wait;
	// FORCE (1) wakes every waiter with CELL_ECANCELED, then destroys.
	const s32 mode = static_cast<s32>(s.gpr[4]);
	if (mode != 0 && mode != kEventQueueDestroyForce)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_event_queue(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventQueue& q = event_queues_[static_cast<std::size_t>(i)];
	if (mode == 0 && !q.waiters.empty())
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}

	while (!q.waiters.empty())
	{
		const u32 w = q.waiters.front();
		q.waiters.erase(q.waiters.begin());
		wake_thread(w);
		threads_[w].ctx.gpr[3] = kCellEcanceled; // deliver the cancel status
	}
	q.events.clear();
	q.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_queue_receive(ppu::PpuState& s)
{
	// sys_event_queue_receive(id, dummy_event, timeout): the event payload is
	// delivered in r4..r7 (source, data1, data2, data3), not through the
	// dummy_event pointer, mirroring RPCS3/hardware. Blocks when empty; the
	// timeout is accepted but not honored (no RTC driver yet).
	const s32 i = find_event_queue(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventQueue& q = event_queues_[static_cast<std::size_t>(i)];
	if (q.type != kEventQueuePpu)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (!q.events.empty())
	{
		const KernelEvent e = q.events.front();
		q.events.erase(q.events.begin());
		s.gpr[4] = e.source;
		s.gpr[5] = e.data1;
		s.gpr[6] = e.data2;
		s.gpr[7] = e.data3;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (threads_.empty())
	{
		// No scheduler table to park the caller in (bare dispatch).
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	q.waiters.push_back(current_);
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_event_queue_tryreceive(ppu::PpuState& s)
{
	// sys_event_queue_tryreceive(id, sys_event_t* array, s32 size, u32* number):
	// copies up to `size` queued events (32 bytes each) and writes the count.
	const u32 array_ptr = static_cast<u32>(s.gpr[4]);
	const s32 size = static_cast<s32>(s.gpr[5]);
	const u32 number_ptr = static_cast<u32>(s.gpr[6]);
	if (number_ptr == 0 || !s.mem.valid(number_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (size < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_event_queue(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventQueue& q = event_queues_[static_cast<std::size_t>(i)];
	if (q.type != kEventQueuePpu)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	const u32 count = std::min<u32>(static_cast<u32>(size), static_cast<u32>(q.events.size()));
	if (count != 0 && (array_ptr == 0 || !s.mem.valid(array_ptr, count * 32u)))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	for (u32 n = 0; n < count; n++)
	{
		const KernelEvent e = q.events.front();
		q.events.erase(q.events.begin());
		const u32 at = array_ptr + n * 32u;
		write_be_u64(s, at, e.source);
		write_be_u64(s, at + 8, e.data1);
		write_be_u64(s, at + 16, e.data2);
		write_be_u64(s, at + 24, e.data3);
	}
	write_be_u32(s, number_ptr, count);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_queue_drain(ppu::PpuState& s)
{
	const s32 i = find_event_queue(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	event_queues_[static_cast<std::size_t>(i)].events.clear();
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_port_create(ppu::PpuState& s)
{
	// sys_event_port_create(u32* eport_id, s32 port_type, u64 name)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const s32 type = static_cast<s32>(s.gpr[4]);
	if (id_ptr == 0 || !s.mem.valid(id_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (type != kEventPortLocal && type != kEventPortIpc)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelEventPort p;
	p.alive = true;
	p.id = next_sync_id_++;
	p.type = type;
	p.name = s.gpr[5];

	// Out-param, then grow (push_back may reallocate `event_ports_`).
	write_be_u32(s, id_ptr, p.id);
	s.gpr[3] = kCellOk;
	event_ports_.push_back(std::move(p));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_port_destroy(ppu::PpuState& s)
{
	const s32 i = find_event_port(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventPort& p = event_ports_[static_cast<std::size_t>(i)];
	if (p.queue_id != 0)
	{
		s.gpr[3] = kCellEisconn; // must disconnect before destroying
		return DispatchResult::Continue;
	}
	p.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_port_connect_local(ppu::PpuState& s)
{
	// sys_event_port_connect_local(eport_id, equeue_id)
	const s32 pi = find_event_port(static_cast<u32>(s.gpr[3]));
	const s32 qi = find_event_queue(static_cast<u32>(s.gpr[4]));
	if (pi < 0 || qi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventPort& p = event_ports_[static_cast<std::size_t>(pi)];
	if (p.type != kEventPortLocal)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (p.queue_id != 0)
	{
		s.gpr[3] = kCellEisconn;
		return DispatchResult::Continue;
	}
	p.queue_id = event_queues_[static_cast<std::size_t>(qi)].id;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_port_disconnect(ppu::PpuState& s)
{
	const s32 i = find_event_port(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventPort& p = event_ports_[static_cast<std::size_t>(i)];
	if (p.queue_id == 0)
	{
		s.gpr[3] = kCellEnotconn;
		return DispatchResult::Continue;
	}
	p.queue_id = 0;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

bool PpuKernel::event_queue_post(u32 qi, const KernelEvent& e)
{
	KernelEventQueue& q = event_queues_[qi];
	if (!q.waiters.empty())
	{
		// A blocked receiver takes the event straight into r4..r7.
		const u32 w = q.waiters.front();
		q.waiters.erase(q.waiters.begin());
		threads_[w].ctx.gpr[4] = e.source;
		threads_[w].ctx.gpr[5] = e.data1;
		threads_[w].ctx.gpr[6] = e.data2;
		threads_[w].ctx.gpr[7] = e.data3;
		wake_thread(w);
		return true;
	}
	if (q.events.size() >= q.size)
	{
		return false; // queue full: caller reports EBUSY (timer events are dropped)
	}
	q.events.push_back(e);
	return true;
}

DispatchResult PpuKernel::handle_event_port_send(ppu::PpuState& s)
{
	// sys_event_port_send(eport_id, data1, data2, data3): forwards to the
	// connected queue. If a receiver waits, the event goes straight to its
	// r4..r7; otherwise it is queued, or EBUSY once the queue is full.
	const s32 i = find_event_port(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventPort& p = event_ports_[static_cast<std::size_t>(i)];
	if (p.queue_id == 0)
	{
		s.gpr[3] = kCellEnotconn;
		return DispatchResult::Continue;
	}
	const s32 qi = find_event_queue(p.queue_id);
	if (qi < 0)
	{
		s.gpr[3] = kCellEnotconn; // queue vanished under the port
		return DispatchResult::Continue;
	}
	const u64 source = p.name != 0 ? p.name : ((u64{pid_} << 32) | u64{p.id});
	const KernelEvent e{source, s.gpr[4], s.gpr[5], s.gpr[6]};
	s.gpr[3] = event_queue_post(static_cast<u32>(qi), e) ? kCellOk : kCellEbusy;
	return DispatchResult::Continue;
}

// ---- event flags (slice G) -----------------------------------------------

DispatchResult PpuKernel::handle_event_flag_create(ppu::PpuState& s)
{
	// sys_event_flag_create(u32* id, sys_event_flag_attribute_t* attr, u64 init)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[4]);
	if (id_ptr == 0 || attr_ptr == 0 || !s.mem.valid(id_ptr, 4) || !s.mem.valid(attr_ptr, 32))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	const u32 protocol = read_be_u32(s, attr_ptr);                   // +0
	const s32 type = static_cast<s32>(read_be_u32(s, attr_ptr + 20)); // +20
	if (protocol != kSyncProtocolFifo && protocol != kSyncProtocolPriority)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (static_cast<u32>(type) != kSyncWaiterSingle && static_cast<u32>(type) != kSyncWaiterMultiple)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelEventFlag f;
	f.alive = true;
	f.id = next_sync_id_++;
	f.protocol = protocol;
	f.type = type;
	f.name = read_be_u64(s, attr_ptr + 24); // +24 (name_u64)
	f.pattern = s.gpr[5];                   // init

	// Out-param, then grow (push_back may reallocate `event_flags_`).
	write_be_u32(s, id_ptr, f.id);
	s.gpr[3] = kCellOk;
	event_flags_.push_back(std::move(f));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_flag_destroy(ppu::PpuState& s)
{
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	if (!f.waiters.empty())
	{
		s.gpr[3] = kCellEbusy; // waiters must be released first
		return DispatchResult::Continue;
	}
	f.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_flag_wait(ppu::PpuState& s)
{
	// sys_event_flag_wait(id, bitptn, mode, u64* result, timeout): if the
	// pattern already satisfies the wait it returns immediately; otherwise the
	// caller parks in `waiters` (FIFO). The timeout is accepted but not honored.
	const u32 mode = static_cast<u32>(s.gpr[5]);
	const u32 result_ea = static_cast<u32>(s.gpr[6]);
	if (!event_flag_mode_ok(mode))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (result_ea != 0 && !s.mem.valid(result_ea, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	if (f.pending_count != 0)
	{
		const u64 pending_pattern = f.pattern | f.pending_bits;
		u64 check_pattern = pending_pattern;
		u64 pending_result = 0;
		if (event_flag_check_pattern(check_pattern, s.gpr[4], mode, pending_result))
		{
			f.pattern = pending_pattern;
			--f.pending_count;
			if (f.pending_count == 0)
			{
				f.pending_bits = 0;
			}
		}
	}
	u64 result = 0;
	if (event_flag_check_pattern(f.pattern, s.gpr[4], mode, result))
	{
		if (result_ea != 0)
		{
			write_be_u64(s, result_ea, result);
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (f.type == static_cast<s32>(kSyncWaiterSingle) && !f.waiters.empty())
	{
		s.gpr[3] = kCellEperm; // single-waiter flag already has a waiter
		return DispatchResult::Continue;
	}
	f.waiters.push_back(EventFlagWaiter{current_, result_ea});
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_event_flag_trywait(ppu::PpuState& s)
{
	// sys_event_flag_trywait(id, bitptn, mode, u64* result)
	const u32 mode = static_cast<u32>(s.gpr[5]);
	const u32 result_ea = static_cast<u32>(s.gpr[6]);
	if (!event_flag_mode_ok(mode))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (result_ea != 0 && !s.mem.valid(result_ea, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	u64 result = 0;
	if (event_flag_check_pattern(f.pattern, s.gpr[4], mode, result))
	{
		if (result_ea != 0)
		{
			write_be_u64(s, result_ea, result);
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (result_ea != 0)
	{
		write_be_u64(s, result_ea, 0); // RPCS3 stores 0 on failure
	}
	s.gpr[3] = kCellEbusy;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_flag_set(ppu::PpuState& s)
{
	// sys_event_flag_set(id, bitptn): OR the bits in, then wake every waiter
	// whose condition the evolving pattern satisfies (FIFO), applying their
	// CLEAR/CLEAR_ALL side effects as we go.
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	const u64 bitptn = s.gpr[4];
	if ((f.pattern & bitptn) == bitptn)
	{
		s.gpr[3] = kCellOk; // already set, nothing to wake
		return DispatchResult::Continue;
	}
	f.pattern |= bitptn;

	std::vector<EventFlagWaiter> remaining;
	remaining.reserve(f.waiters.size());
	for (const EventFlagWaiter& w : f.waiters)
	{
		ppu::PpuState& wt = threads_[w.thread].ctx;
		u64 result = 0;
		if (event_flag_check_pattern(f.pattern, wt.gpr[4], static_cast<u32>(wt.gpr[5]), result))
		{
			if (w.result_ea != 0)
			{
				write_be_u64(s, w.result_ea, result);
			}
			wt.gpr[6] = result;
			wake_thread(w.thread);
		}
		else
		{
			remaining.push_back(w);
		}
	}
	f.waiters = std::move(remaining);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

bool PpuKernel::signal_event_flag(u32 id, u64 bitptn)
{
	const s32 i = find_event_flag(id);
	if (i < 0)
	{
		return false;
	}
	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	if ((f.pattern & bitptn) == bitptn)
	{
		return true;
	}
	f.pattern |= bitptn;

	std::vector<EventFlagWaiter> remaining;
	remaining.reserve(f.waiters.size());
	for (const EventFlagWaiter& w : f.waiters)
	{
		ppu::PpuState& wt = threads_[w.thread].ctx;
		u64 result = 0;
		if (event_flag_check_pattern(f.pattern, wt.gpr[4], static_cast<u32>(wt.gpr[5]), result))
		{
			if (w.result_ea != 0)
			{
				write_be_u64(wt, w.result_ea, result);
			}
			wt.gpr[6] = result;
			wake_thread(w.thread);
		}
		else
		{
			remaining.push_back(w);
		}
	}
	f.waiters = std::move(remaining);
	return true;
}

bool PpuKernel::signal_event_flag_pending(u32 id, u64 bitptn)
{
	const s32 i = find_event_flag(id);
	if (i < 0)
	{
		return false;
	}
	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	if (f.pending_count < 0xffffu)
	{
		++f.pending_count;
	}
	f.pending_bits |= bitptn;
	if (f.waiters.empty())
	{
		return true;
	}
	const std::size_t before = f.waiters.size();
	signal_event_flag(id, f.pending_bits);
	const std::size_t woken = before - f.waiters.size();
	for (std::size_t n = 0; n < woken && f.pending_count != 0; ++n)
	{
		--f.pending_count;
	}
	if (f.pending_count == 0)
	{
		f.pending_bits = 0;
	}
	return true;
}

DispatchResult PpuKernel::handle_event_flag_clear(ppu::PpuState& s)
{
	// sys_event_flag_clear(id, bitptn). NOTE: RPCS3 (subjectively incorrectly)
	// masks the pattern with `pattern &= bitptn` rather than clearing the named
	// bits (`pattern &= ~bitptn`). Mirrored verbatim for differential fidelity.
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	event_flags_[static_cast<std::size_t>(i)].pattern &= s.gpr[4];
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_flag_cancel(ppu::PpuState& s)
{
	// sys_event_flag_cancel(id, u32* num): wake all waiters with CELL_ECANCELED
	// and report how many were released.
	const u32 num_ptr = static_cast<u32>(s.gpr[4]);
	if (num_ptr != 0 && !s.mem.valid(num_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (num_ptr != 0)
	{
		write_be_u32(s, num_ptr, 0);
	}
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}

	KernelEventFlag& f = event_flags_[static_cast<std::size_t>(i)];
	const u64 pattern = f.pattern;
	u32 value = 0;
	for (const EventFlagWaiter& w : f.waiters)
	{
		ppu::PpuState& wt = threads_[w.thread].ctx;
		if (w.result_ea != 0)
		{
			write_be_u64(s, w.result_ea, pattern);
		}
		wt.gpr[6] = pattern;
		wake_thread(w.thread);
		wt.gpr[3] = kCellEcanceled; // wake_thread wrote CELL_OK
		value++;
	}
	f.waiters.clear();
	if (num_ptr != 0)
	{
		write_be_u32(s, num_ptr, value);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_event_flag_get(ppu::PpuState& s)
{
	// sys_event_flag_get(id, u64* flags): copy the current pattern out.
	const u32 flags_ptr = static_cast<u32>(s.gpr[4]);
	const s32 i = find_event_flag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		if (flags_ptr != 0 && s.mem.valid(flags_ptr, 8))
		{
			write_be_u64(s, flags_ptr, 0);
		}
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (flags_ptr == 0 || !s.mem.valid(flags_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u64(s, flags_ptr, event_flags_[static_cast<std::size_t>(i)].pattern);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- lightweight mutexes (slice H: _sys_lwmutex_*) -----------------------

DispatchResult PpuKernel::handle_lwmutex_create(ppu::PpuState& s)
{
	// _sys_lwmutex_create(u32* id, u32 protocol, sys_lwmutex_t* control, s32
	// has_name, u64 name). The control block is owned by the guest fast path;
	// the kernel keeps only the protocol/name (RPCS3 never dereferences it).
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	if (id_ptr == 0 || !s.mem.valid(id_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 protocol = static_cast<u32>(s.gpr[4]);
	if (protocol != kSyncProtocolFifo && protocol != kSyncProtocolRetry && protocol != kSyncProtocolPriority)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 has_name = static_cast<s32>(s.gpr[6]);

	KernelLwmutex m;
	m.alive = true;
	m.id = next_sync_id_++;
	m.protocol = protocol;
	m.name = has_name < 0 ? s.gpr[7] : 0; // name honored only for named objects

	write_be_u32(s, id_ptr, m.id);
	s.gpr[3] = kCellOk;
	lwmutexes_.push_back(m);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwmutex_destroy(ppu::PpuState& s)
{
	const s32 i = find_lwmutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (!m.waiters.empty())
	{
		s.gpr[3] = kCellEbusy; // contention must clear first (RPCS3 load_sq gate)
		return DispatchResult::Continue;
	}
	m.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwmutex_lock(ppu::PpuState& s)
{
	// _sys_lwmutex_lock(id, timeout): the timeout is accepted but not honored.
	const s32 i = find_lwmutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (m.owner == static_cast<s32>(current_))
	{
		if (m.recursive != kSyncRecursive)
		{
			s.gpr[3] = kCellEdeadlk;
			return DispatchResult::Continue;
		}
		if (m.recursive_count == 0xffffffffu)
		{
			s.gpr[3] = kCellEkresource;
			return DispatchResult::Continue;
		}
		++m.recursive_count;
		lwmutex_guest_update(s, m, current_thread_id());
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	const bool free = m.owner == kLwmutexNoOwner && m.waiters.empty();
	if (free)
	{
		m.owner = static_cast<s32>(current_);
		m.recursive_count = 0;
		// A pending unlock2 shutdown bit makes this acquisition report EBUSY.
		s.gpr[3] = m.ebusy_pending ? kCellEbusy : kCellOk;
		m.ebusy_pending = false;
		lwmutex_guest_update(s, m, current_thread_id());
		return DispatchResult::Continue;
	}
	m.waiters.push_back(LwmutexWaiter{current_, false});
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_lwmutex_trylock(ppu::PpuState& s)
{
	const s32 i = find_lwmutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	const bool free = m.owner == kLwmutexNoOwner && m.waiters.empty();
	if (free && !m.ebusy_pending)
	{
		m.owner = static_cast<s32>(current_);
		m.recursive_count = 0;
		lwmutex_guest_update(s, m, current_thread_id());
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEbusy;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwmutex_unlock(ppu::PpuState& s)
{
	// RPCS3 does not verify ownership: the lock is handed to the FIFO head
	// waiter, or marked free when nobody waits.
	const s32 i = find_lwmutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (!m.waiters.empty())
	{
		const u32 w = m.waiters.front().thread;
		m.waiters.erase(m.waiters.begin());
		m.owner = static_cast<s32>(w);
		m.recursive_count = 0;
		lwmutex_guest_update(s, m, threads_[w].id);
		wake_thread(w); // resumes the blocked lock with CELL_OK
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	m.owner = kLwmutexNoOwner;
	m.recursive_count = 0;
	m.ebusy_pending = false; // a plain unlock clears any pending unlock2 bit
	lwmutex_guest_update(s, m, 0xFFFFFFFFu);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwmutex_unlock2(ppu::PpuState& s)
{
	// `_sys_lwmutex_unlock2` performs the same handoff but the woken/next
	// locker observes CELL_EBUSY (RPCS3 SYS_SYNC_FIFO shutdown bit).
	const s32 i = find_lwmutex(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (!m.waiters.empty())
	{
		const u32 w = m.waiters.front().thread;
		m.waiters.erase(m.waiters.begin());
		m.owner = static_cast<s32>(w);
		m.recursive_count = 0;
		lwmutex_guest_update(s, m, threads_[w].id);
		wake_thread(w);
		threads_[w].ctx.gpr[3] = kCellEbusy; // the woken lock reports EBUSY
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	m.owner = kLwmutexNoOwner;
	m.recursive_count = 0;
	m.ebusy_pending = true;
	lwmutex_guest_update(s, m, 0xFFFFFFFFu);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- lightweight condition variables (slice W) ---------------------------

DispatchResult PpuKernel::handle_lwcond_create(ppu::PpuState& s)
{
	// _sys_lwcond_create(u32* lwcond_id, u32 lwmutex_id, sys_lwcond_t* control,
	// u64 name). The control block belongs to the guest fast path (like
	// lwmutex); the kernel only records the paired lwmutex and validates that it
	// exists (RPCS3 also derives the protocol from it).
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	if (id_ptr == 0 || !s.mem.valid(id_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 lwmutex_id = static_cast<u32>(s.gpr[4]);
	if (find_lwmutex(lwmutex_id) < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}

	KernelLwcond c;
	c.alive = true;
	c.id = next_sync_id_++;
	c.lwmutex_id = lwmutex_id;
	write_be_u32(s, id_ptr, c.id);
	s.gpr[3] = kCellOk;
	lwconds_.push_back(c);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwcond_destroy(ppu::PpuState& s)
{
	// _sys_lwcond_destroy(lwcond_id): busy while waiters are parked (RPCS3
	// refuses on a non-empty sleep queue).
	const s32 i = find_lwcond(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(i)];
	if (!c.waiters.empty())
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	c.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwcond_queue_wait(ppu::PpuState& s)
{
	// _sys_lwcond_queue_wait(lwcond_id, lwmutex_id, timeout): parks the caller
	// on the cond and releases the lwmutex (handed to its head waiter, or marked
	// free). Either object missing is ESRCH (RPCS3). The timeout is accepted but
	// not honored (codebase-wide convention).
	const s32 ci = find_lwcond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const s32 mi = find_lwmutex(static_cast<u32>(s.gpr[4]));
	if (mi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(ci)];
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(mi)];

	c.waiters.push_back(current_);
	if (!m.waiters.empty())
	{
		const u32 w = m.waiters.front().thread;
		m.waiters.erase(m.waiters.begin());
		m.owner = static_cast<s32>(w);
		wake_thread(w); // the released lock resumes its head waiter with CELL_OK
		return DispatchResult::Blocked;
	}
	m.owner = kLwmutexNoOwner;
	m.ebusy_pending = false; // releasing the lock clears any pending unlock2 bit
	return DispatchResult::Blocked;
}

// Wakes/queues one lwcond waiter. `mode` follows RPCS3: 1 = hand the lwmutex to
// the waiter (owner if free, otherwise queued behind existing waiters); 2 =
// wake with CELL_EBUSY and no mutex touch (the lwmutex id is not even trusted);
// 3 = caller keeps the mutex, waiter is only woken. `kSyncNoThread` selects the FIFO head.
DispatchResult PpuKernel::handle_lwcond_signal(ppu::PpuState& s)
{
	const u32 mode = static_cast<u32>(s.gpr[6]);
	if (mode < 1 || mode > 3)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 ci = find_lwcond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 target = static_cast<u32>(s.gpr[5]);
	if (target != kSyncNoThread && find_thread(target) < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const s32 mi = mode == 2 ? -1 : find_lwmutex(static_cast<u32>(s.gpr[4]));
	if (mode != 2 && mi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(ci)];

	if (target == kSyncNoThread && c.waiters.empty())
	{
		switch (mode)
		{
		case 2: s.gpr[3] = kCellOk; break;     // try-signal, nobody waiting
		case 3: s.gpr[3] = kCellEnoent; break; // must-wake, nobody waiting
		default: s.gpr[3] = kCellEperm; break; // plain signal, nobody waiting
		}
		return DispatchResult::Continue;
	}

	u32 w;
	if (target == kSyncNoThread)
	{
		w = c.waiters.front();
		c.waiters.erase(c.waiters.begin());
	}
	else
	{
		const auto it = std::find(c.waiters.begin(), c.waiters.end(), target);
		if (it == c.waiters.end())
		{
			s.gpr[3] = kCellEperm; // targeted id is not a waiter
			return DispatchResult::Continue;
		}
		w = *it;
		c.waiters.erase(it);
	}

	if (mode == 2)
	{
		wake_thread(w);
		threads_[w].ctx.gpr[3] = kCellEbusy;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}

	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(mi)];
	if (mode == 3) // caller keeps the mutex; the waiter only wakes
	{
		wake_thread(w);
	}
	else if (m.owner == kLwmutexNoOwner && m.waiters.empty())
	{
		m.owner = static_cast<s32>(w);
		wake_thread(w); // resumes the parked queue_wait with CELL_OK, now owner
	}
	else // mode 1: pass the mutex on; queue behind existing lock waiters
	{
		m.waiters.push_back(LwmutexWaiter{w, false});
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_lwcond_signal_all(ppu::PpuState& s)
{
	// _sys_lwcond_signal_all(lwcond_id, lwmutex_id, mode): only modes 1 and 2
	// are valid (RPCS3). Mode 1 hands the lwmutex to the head waiter (the rest
	// queue behind existing lock waiters) and returns the number of waiters
	// (0 = CELL_OK when empty); mode 2 wakes every waiter with CELL_EBUSY.
	const u32 mode = static_cast<u32>(s.gpr[5]);
	if (mode < 1 || mode > 2)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 ci = find_lwcond(static_cast<u32>(s.gpr[3]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const s32 mi = mode == 2 ? -1 : find_lwmutex(static_cast<u32>(s.gpr[4]));
	if (mode != 2 && mi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(ci)];

	u32 woken = 0;
	for (const u32 w : c.waiters)
	{
		if (mode == 2)
		{
			wake_thread(w);
			threads_[w].ctx.gpr[3] = kCellEbusy;
		}
		else
		{
			KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(mi)];
			if (m.owner == kLwmutexNoOwner && m.waiters.empty())
			{
				m.owner = static_cast<s32>(w);
				wake_thread(w);
			}
			else
			{
				m.waiters.push_back(LwmutexWaiter{w, false});
			}
		}
		woken++;
	}
	c.waiters.clear();
	s.gpr[3] = mode == 1 ? static_cast<u32>(woken) : kCellOk;
	return DispatchResult::Continue;
}

// ---- timers (slice I) ----------------------------------------------------

void PpuKernel::timer_fire_due(KernelTimer& t)
{
	while (t.alive && t.state == kSysTimerStateRun && guest_time_ns_ >= t.expire)
	{
		if (t.queue_id != 0)
		{
			const s32 qi = find_event_queue(t.queue_id);
			if (qi >= 0)
			{
				// The 4th field is the timestamp the timer expired at.
				event_queue_post(static_cast<u32>(qi),
					KernelEvent{t.source, t.data1, t.data2, t.expire});
			}
		}
		if (t.period != 0)
		{
			t.expire += t.period;
		}
		else
		{
			t.state = kSysTimerStateStop;
		}
	}
}

void PpuKernel::fire_due_timers()
{
	for (KernelTimer& t : timers_)
	{
		timer_fire_due(t);
	}
}

DispatchResult PpuKernel::handle_timer_create(ppu::PpuState& s)
{
	// sys_timer_create(u32* timer_id)
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	if (id_ptr == 0 || !s.mem.valid(id_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	KernelTimer t;
	t.alive = true;
	t.id = next_sync_id_++;
	write_be_u32(s, id_ptr, t.id);
	s.gpr[3] = kCellOk;
	timers_.push_back(t);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_destroy(ppu::PpuState& s)
{
	// sys_timer_destroy(u32 timer_id)
	const s32 i = find_timer(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelTimer& t = timers_[static_cast<std::size_t>(i)];
	if (t.queue_id != 0)
	{
		s.gpr[3] = kCellEisconn; // still connected to an event queue
		return DispatchResult::Continue;
	}
	t.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_get_information(ppu::PpuState& s)
{
	// sys_timer_get_information(u32 timer_id, sys_timer_information_t* info)
	const s32 i = find_timer(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 info_ptr = static_cast<u32>(s.gpr[4]);
	if (info_ptr == 0 || !s.mem.valid(info_ptr, 24))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	KernelTimer& t = timers_[static_cast<std::size_t>(i)];
	timer_fire_due(t); // an expired timer updates its state first
	const bool run = t.state == kSysTimerStateRun;
	write_be_u64(s, info_ptr + 0, run ? t.expire : 0);
	write_be_u64(s, info_ptr + 8, run ? t.period : 0);
	write_be_u32(s, info_ptr + 16, t.state);
	write_be_u32(s, info_ptr + 20, 0);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_start(ppu::PpuState& s)
{
	// _sys_timer_start(u32 timer_id, u64 base_time, u64 period)
	const u64 period = s.gpr[5];
	if (period != 0 && period < kTimerMinPeriodNs)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_timer(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelTimer& t = timers_[static_cast<std::size_t>(i)];
	if (t.queue_id == 0)
	{
		s.gpr[3] = kCellEnotconn;
		return DispatchResult::Continue;
	}
	timer_fire_due(t);
	if (t.state != kSysTimerStateStop)
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}

	const u64 base_time = s.gpr[4];
	const u64 start_time = guest_time_ns_;
	if (period == 0 && start_time >= base_time)
	{
		s.gpr[3] = kCellEtimedout; // one-shot already in the past
		return DispatchResult::Continue;
	}
	if (period == 0)
	{
		t.expire = base_time;
	}
	else if (base_time == 0)
	{
		t.expire = start_time + period;
	}
	else if (start_time < base_time + period)
	{
		t.expire = base_time + period;
	}
	else
	{
		// Realign the phase to `base_time` and step to the next future tick.
		const u64 aligned = start_time - start_time % period + base_time % period;
		t.expire = aligned + (aligned < start_time ? period : 0);
	}
	t.period = period;
	t.state = kSysTimerStateRun;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_stop(ppu::PpuState& s)
{
	// sys_timer_stop(u32 timer_id)
	const s32 i = find_timer(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelTimer& t = timers_[static_cast<std::size_t>(i)];
	timer_fire_due(t);
	t.state = kSysTimerStateStop;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_connect_event_queue(ppu::PpuState& s)
{
	// sys_timer_connect_event_queue(u32 timer_id, u32 queue_id, u64 name,
	//                               u64 data1, u64 data2)
	const s32 i = find_timer(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const s32 qi = find_event_queue(static_cast<u32>(s.gpr[4]));
	if (qi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelTimer& t = timers_[static_cast<std::size_t>(i)];
	if (t.queue_id != 0)
	{
		s.gpr[3] = kCellEisconn;
		return DispatchResult::Continue;
	}
	t.queue_id = event_queues_[static_cast<std::size_t>(qi)].id;
	t.source = s.gpr[5] != 0 ? s.gpr[5] : ((u64{pid_} << 32) | u64{t.id});
	t.data1 = s.gpr[6];
	t.data2 = s.gpr[7];
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_disconnect_event_queue(ppu::PpuState& s)
{
	// sys_timer_disconnect_event_queue(u32 timer_id)
	const s32 i = find_timer(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelTimer& t = timers_[static_cast<std::size_t>(i)];
	timer_fire_due(t);
	t.state = kSysTimerStateStop;
	if (t.queue_id == 0)
	{
		s.gpr[3] = kCellEnotconn;
		return DispatchResult::Continue;
	}
	t.queue_id = 0;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_usleep(ppu::PpuState& s)
{
	// sys_timer_usleep(u64 usec). With a scheduler table the caller leaves the
	// ready queue until virtual time reaches the deadline; the idle path then
	// fast-forwards to it, so lower-priority threads get a turn. A bare state
	// (direct dispatch in tests) keeps the old advance-clock semantics.
	service_gcm(s);
	const u64 ns = s.gpr[3] * 1000;
	if (!threads_.empty() && current_ < threads_.size())
	{
		if (ns != 0)
		{
			threads_[current_].sleeping = true;
			threads_[current_].sleep_until_ns = guest_time_ns_ + ns;
			s.gpr[3] = kCellOk;
			return DispatchResult::Blocked;
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::ThreadYield;
	}
	if (ns != 0)
	{
		guest_time_ns_ += ns;
		fire_due_timers();
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_timer_sleep(ppu::PpuState& s)
{
	// sys_timer_sleep(u32 sec): same blocking model as sys_timer_usleep.
	service_gcm(s);
	const u32 secs = static_cast<u32>(s.gpr[3]);
	const u64 ns = u64{secs} * 1000000000ull;
	if (!threads_.empty() && current_ < threads_.size())
	{
		if (ns != 0)
		{
			threads_[current_].sleeping = true;
			threads_[current_].sleep_until_ns = guest_time_ns_ + ns;
			s.gpr[3] = kCellOk;
			return DispatchResult::Blocked;
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::ThreadYield;
	}
	if (ns != 0)
	{
		guest_time_ns_ += ns;
		fire_due_timers();
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- interrupt tags (slice I) --------------------------------------------

DispatchResult PpuKernel::handle_interrupt_tag_create(ppu::PpuState& s)
{
	// sys_interrupt_tag_create(u32* intrtag, u32 intrsrc, u64 intrh).
	// RPCS3 stubs this syscall as unsupported; we model a real tag so the
	// establish/eoi/disestablish lifecycle is exercisable (documented
	// deviation). intrsrc/intrh are accepted and ignored.
	const u32 id_ptr = static_cast<u32>(s.gpr[3]);
	if (id_ptr == 0 || !s.mem.valid(id_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	KernelIntTag t;
	t.alive = true;
	t.id = next_sync_id_++;
	write_be_u32(s, id_ptr, t.id);
	s.gpr[3] = kCellOk;
	int_tags_.push_back(t);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_interrupt_tag_destroy(ppu::PpuState& s)
{
	// sys_interrupt_tag_destroy(u32 intrtag)
	const s32 i = find_int_tag(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelIntTag& t = int_tags_[static_cast<std::size_t>(i)];
	if (t.handler != 0)
	{
		s.gpr[3] = kCellEbusy; // a handler is still established
		return DispatchResult::Continue;
	}
	t.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_interrupt_thread_establish(ppu::PpuState& s)
{
	// _sys_interrupt_thread_establish(u32* ih, u32 intrtag, u32 intrthread,
	//                                 u64 arg1, u64 arg2)
	const s32 ti = find_int_tag(static_cast<u32>(s.gpr[4]));
	if (ti < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const s32 thi = find_thread(static_cast<u32>(s.gpr[5]));
	if (thi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (threads_[static_cast<std::size_t>(thi)].interrupt_thread)
	{
		s.gpr[3] = kCellEagain; // already the handler of another tag
		return DispatchResult::Continue;
	}
	if (int_tags_[static_cast<std::size_t>(ti)].handler != 0)
	{
		s.gpr[3] = kCellEstat; // tag already has a handler
		return DispatchResult::Continue;
	}
	const u32 ih_ptr = static_cast<u32>(s.gpr[3]);
	if (ih_ptr == 0 || !s.mem.valid(ih_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	PpuVirtualThread& th = threads_[static_cast<std::size_t>(thi)];
	KernelIntServ v;
	v.alive = true;
	v.id = next_sync_id_++;
	v.tag_id = int_tags_[static_cast<std::size_t>(ti)].id;
	v.thread = th.id;
	v.arg1 = s.gpr[6];
	v.arg2 = s.gpr[7];
	v.entry = th.interrupt_entry;
	v.toc = th.interrupt_toc;
	int_tags_[static_cast<std::size_t>(ti)].handler = v.id;
	th.interrupt_thread = true;
	if (th.interrupt_created)
	{
		const auto it = std::find(ready_.begin(), ready_.end(), static_cast<u32>(thi));
		if (it != ready_.end())
		{
			ready_.erase(it);
		}
		copy_interrupt_state(th.ctx, th.interrupt_saved);
		th.started = true;
		th.interrupt_parked = true;
	}
	write_be_u32(s, ih_ptr, v.id);
	s.gpr[3] = kCellOk;
	int_servs_.push_back(v);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_interrupt_thread_eoi(ppu::PpuState&)
{
	if (current_ >= threads_.size())
	{
		return DispatchResult::Continue;
	}
	const u32 tid = threads_[current_].id;
	for (std::size_t i = 0; i < int_servs_.size(); ++i)
	{
		KernelIntServ& v = int_servs_[i];
		if (v.thread != tid || !v.executing || (!v.alive && !v.joining))
		{
			continue;
		}
		finish_interrupt_handler(current_, i);
		if (v.joining)
		{
			complete_interrupt_join(i);
		}
		return DispatchResult::InterruptEoi;
	}
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_interrupt_thread_disestablish(ppu::PpuState& s)
{
	// _sys_interrupt_thread_disestablish(u32 ih, u64* r13)
	const u32 ih = static_cast<u32>(s.gpr[3]);
	const u32 r13_ptr = static_cast<u32>(s.gpr[4]);
	const s32 si = find_int_serv(ih);
	if (si >= 0)
	{
		KernelIntServ& v = int_servs_[static_cast<std::size_t>(si)];
		const s32 thi = find_thread(v.thread);
		if (thi < 0)
		{
			s.gpr[3] = kCellEsrch;
			return DispatchResult::Continue;
		}
		const u32 joiner = current_ < threads_.size() ? current_ : 0;
		v.alive = false;
		v.joining = true;
		v.joiner = joiner;
		v.joiner_r13_ea = r13_ptr;
		const s32 ti = find_int_tag(v.tag_id);
		if (ti >= 0)
		{
			int_tags_[static_cast<std::size_t>(ti)].handler = 0;
		}
		s.gpr[3] = kCellOk;
		if (v.executing)
		{
			v.joiner_blocked = true;
			return DispatchResult::Blocked;
		}
		complete_interrupt_join(static_cast<std::size_t>(si));
		return DispatchResult::Continue;
	}
	s32 thi = -1;
	for (std::size_t i = 0; i < threads_.size(); ++i)
	{
		if (!threads_[i].exited && threads_[i].id == ih)
		{
			thi = static_cast<s32>(i);
			break;
		}
	}
	if (thi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	write_be_u64(s, r13_ptr, threads_[static_cast<std::size_t>(thi)].ctx.gpr[13]);
	finish_interrupt_thread(static_cast<std::size_t>(thi), 0, 0);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- spu subsystem (slice J: sys_spu_initialize / raw and isolated spus) ---

// Returns the class slot index for a raw/isolated spu interrupt class id (0 or
// 2, rpcs3 `raw_spu::int_class`), or -1 for any other class.
static s32 spu_class_slot(u32 class_id)
{
	if (class_id == kSpuIntClass0)
	{
		return 0;
	}
	if (class_id == kSpuIntClass2)
	{
		return 1;
	}
	return -1;
}

bool PpuKernel::post_interrupt(u32 tag_id)
{
	const s32 ti = find_int_tag(tag_id);
	if (ti < 0)
	{
		return false;
	}
	KernelIntTag& tag = int_tags_[static_cast<std::size_t>(ti)];
	if (!tag.alive || tag.handler == 0)
	{
		return false;
	}
	const s32 si = find_int_serv(tag.handler);
	if (si < 0)
	{
		return false;
	}
	KernelIntServ& serv = int_servs_[static_cast<std::size_t>(si)];
	if (!serv.alive || serv.pending != 0 || serv.executing)
	{
		return false;
	}
	++serv.pending;
	return true;
}

std::size_t PpuKernel::pending_interrupt_count() const
{
	std::size_t total = 0;
	for (const KernelIntServ& v : int_servs_)
	{
		if (v.alive)
		{
			total += v.pending;
		}
	}
	return total;
}

bool PpuKernel::collect_spu_interrupts()
{
	bool posted = false;
	const s32 slot = spu_class_slot(kSpuIntClass2);
	if (slot < 0)
	{
		return false;
	}
	const std::size_t class_slot = static_cast<std::size_t>(slot);
	for (KernelSpu& spu : spus_)
	{
		if (!spu.alive || !spu.state)
		{
			continue;
		}
		if (spu.state->out_intr_mbox_count != 0 &&
		    (spu.mask[class_slot] & spu::int2::kMailbox) != 0)
		{
			spu.state->set_class_int_stat(1, spu::int2::kMailbox);
		}
		const u64 watched = spu.state->int_stat[class_slot] & spu.mask[class_slot];
		if (watched != 0 && spu.tag[class_slot] != 0 && post_interrupt(spu.tag[class_slot]))
		{
			posted = true;
		}
	}
	return posted;
}

bool PpuKernel::arm_interrupt_handler(std::size_t serv_idx)
{
	KernelIntServ& v = int_servs_[serv_idx];
	const s32 ti = find_thread(v.thread);
	if (ti < 0)
	{
		return false;
	}
	PpuVirtualThread& th = threads_[static_cast<std::size_t>(ti)];
	if (th.exited || !th.started || th.sleeping || th.interrupt_armed)
	{
		return false;
	}
	if (th.interrupt_parked)
	{
		copy_interrupt_state(th.ctx, th.interrupt_saved);
	}
	else
	{
		copy_interrupt_state(th.interrupt_saved, th.ctx);
	}
	constexpr u64 kReturnSentinel = 0x10000000ull;
	th.ctx.lr = kReturnSentinel;
	th.ctx.nia = v.entry;
	th.ctx.gpr[1] = th.interrupt_stack_top;
	th.ctx.gpr[2] = v.toc;
	th.ctx.gpr[3] = v.arg1;
	th.ctx.gpr[4] = v.arg2;
	th.ctx.syscall = 0;
	th.ctx.halted = false;
	th.ctx.illegal = false;
	th.ctx.trap = false;
	th.ctx.fetch_fault = false;
	th.ctx.illegal_pc = 0;
	th.ctx.illegal_word = 0;
	th.ctx.memory_fault = false;
	th.ctx.blocked = false;
	th.interrupt_armed = true;
	v.executing = true;
	--v.pending;
	const auto it = std::find(ready_.begin(), ready_.end(), static_cast<u32>(ti));
	if (it == ready_.end())
	{
		ready_.insert(ready_.begin(), static_cast<u32>(ti));
	}
	else
	{
		ready_.erase(it);
		ready_.insert(ready_.begin(), static_cast<u32>(ti));
	}
	return true;
}

void PpuKernel::finish_interrupt_handler(std::size_t thread_idx, std::size_t serv_idx)
{
	PpuVirtualThread& th = threads_[thread_idx];
	copy_interrupt_state(th.ctx, th.interrupt_saved);
	if (th.interrupt_parked)
	{
		const auto it = std::find(ready_.begin(), ready_.end(), static_cast<u32>(thread_idx));
		if (it != ready_.end())
		{
			ready_.erase(it);
		}
	}
	th.interrupt_armed = false;
	int_servs_[serv_idx].executing = false;
}

void PpuKernel::finish_interrupt_thread(std::size_t thread_idx, u32 r13_ea, u32 joiner_idx)
{
	PpuVirtualThread& th = threads_[thread_idx];
	if (joiner_idx < threads_.size() && r13_ea != 0)
	{
		write_be_u64(threads_[joiner_idx].ctx, r13_ea, th.ctx.gpr[13]);
	}
	th.interrupt_thread = false;
	th.interrupt_parked = false;
	th.interrupt_armed = false;
	th.exited = true;
	const auto it = std::find(ready_.begin(), ready_.end(), static_cast<u32>(thread_idx));
	if (it != ready_.end())
	{
		ready_.erase(it);
	}
	complete_joins(static_cast<u32>(thread_idx));
}

void PpuKernel::complete_interrupt_join(std::size_t serv_idx)
{
	KernelIntServ& v = int_servs_[serv_idx];
	const u32 joiner = v.joiner;
	const u32 r13_ea = v.joiner_r13_ea;
	const bool wake_joiner = v.joiner_blocked;
	const u32 thread_id = v.thread;
	v.alive = false;
	v.joining = false;
	v.joiner_blocked = false;
	v.joiner = 0;
	v.joiner_r13_ea = 0;
	v.pending = 0;
	const s32 ti = find_int_tag(v.tag_id);
	if (ti >= 0)
	{
		int_tags_[static_cast<std::size_t>(ti)].handler = 0;
	}
	const s32 thi = find_thread(thread_id);
	if (thi >= 0)
	{
		finish_interrupt_thread(static_cast<std::size_t>(thi), r13_ea, joiner);
	}
	else if (joiner < threads_.size() && r13_ea != 0)
	{
		write_be_u64(threads_[joiner].ctx, r13_ea, 0);
	}
	if (wake_joiner && joiner < threads_.size() && !threads_[joiner].exited)
	{
		PpuVirtualThread& jt = threads_[joiner];
		jt.ctx.gpr[3] = kCellOk;
		jt.ctx.nia += 4;
		jt.ctx.syscall = 0;
		jt.ctx.halted = false;
		jt.ctx.blocked = false;
		const auto it = std::find(ready_.begin(), ready_.end(), joiner);
		if (it == ready_.end())
		{
			ready_.push_back(joiner);
		}
	}
}

void PpuKernel::pump_interrupts()
{
	collect_spu_interrupts();
	for (std::size_t i = 0; i < int_servs_.size(); ++i)
	{
		KernelIntServ& v = int_servs_[i];
		if (!v.alive || v.pending == 0 || v.executing)
		{
			continue;
		}
		arm_interrupt_handler(i);
	}
}

// Counts live non-isolated (raw) spus, mirroring rpcs3's g_raw_spu_ctr, which
// caps the number of raw spus at 5 regardless of the initialized max_raw.
std::size_t PpuKernel::live_raw_spu_count() const
{
	std::size_t n = 0;
	for (const KernelSpu& spu : spus_)
	{
		if (spu.alive && !spu.isolated)
		{
			n++;
		}
	}
	return n;
}

// ---- Slice L: user-memory heap helpers (RPCS3 lv2_memory_container) ----

bool PpuKernel::budget_take(u64 amount)
{
	if (kDefaultUserMemorySize - mem_default_used_ < amount)
	{
		return false;
	}
	mem_default_used_ += amount;
	return true;
}

void PpuKernel::budget_refund(u64 amount)
{
	mem_default_used_ -= amount;
}

bool PpuKernel::mmap_shm_charge(u32 ct, u64 amount)
{
	if (ct == 0)
	{
		return budget_take(amount);
	}
	for (KernelMemContainer& c : mem_containers_)
	{
		if (c.id == ct)
		{
			if (static_cast<u64>(c.used) + amount > c.size)
			{
				return false;
			}
			c.used += amount;
			return true;
		}
	}
	return false; // unknown container id
}

void PpuKernel::mmap_shm_refund(u32 ct, u64 amount)
{
	if (ct == 0)
	{
		budget_refund(amount);
		return;
	}
	for (KernelMemContainer& c : mem_containers_)
	{
		if (c.id == ct)
		{
			c.used -= amount;
			return;
		}
	}
}

u32 PpuKernel::alloc_mem(u64 size, u32 align, u32 cid)
{
	// First-fit over the sorted (coalesced) free-range list: carve the first
	// range that can host an `align`-aligned block of `size` bytes.
	if (size == 0 || size > static_cast<u64>(kUserAllocEnd) - kUserAllocStart)
	{
		return 0;
	}
	for (std::size_t i = 0; i < mem_free_.size(); i++)
	{
		const KernelMemRange& r = mem_free_[i];
		const u64 cand = (static_cast<u64>(r.addr) + align - 1u) & ~(static_cast<u64>(align) - 1u);
		if (cand + size > static_cast<u64>(r.addr) + r.size)
		{
			continue;
		}
		const std::size_t lo = static_cast<std::size_t>(cand - r.addr);
		const std::size_t hi = static_cast<std::size_t>((static_cast<u64>(r.addr) + r.size) - (cand + size));
		if (lo == 0 && hi == 0)
		{
			mem_free_.erase(mem_free_.begin() + static_cast<std::ptrdiff_t>(i));
		}
		else if (lo == 0)
		{
			mem_free_[i] = KernelMemRange{static_cast<u32>(cand + size), static_cast<u32>(hi)};
		}
		else if (hi == 0)
		{
			mem_free_[i] = KernelMemRange{r.addr, static_cast<u32>(lo)};
		}
		else
		{
			mem_free_[i] = KernelMemRange{r.addr, static_cast<u32>(lo)};
			mem_free_.insert(mem_free_.begin() + static_cast<std::ptrdiff_t>(i + 1),
			                 KernelMemRange{static_cast<u32>(cand + size), static_cast<u32>(hi)});
		}
		mem_allocs_.push_back(KernelMemAlloc{static_cast<u32>(cand), static_cast<u32>(size), cid, align});
		return static_cast<u32>(cand);
	}
	return 0;
}

bool PpuKernel::release_mem(u32 addr)
{
	// Find the allocation by base address, refund its budget, and put its range
	// back into the free list, coalescing with adjacent ranges.
	std::size_t ai = 0;
	for (; ai < mem_allocs_.size(); ai++)
	{
		if (mem_allocs_[ai].addr == addr)
		{
			break;
		}
	}
	if (ai == mem_allocs_.size())
	{
		return false;
	}
	const u32 size = mem_allocs_[ai].size;
	const u32 cid = mem_allocs_[ai].cid;
	mem_allocs_.erase(mem_allocs_.begin() + static_cast<std::ptrdiff_t>(ai));
	mmap_shm_refund(cid, size); // refunds the default budget when cid == 0

	std::size_t i = 0;
	while (i < mem_free_.size() && mem_free_[i].addr < addr)
	{
		i++;
	}
	mem_free_.insert(mem_free_.begin() + static_cast<std::ptrdiff_t>(i), KernelMemRange{addr, size});
	if (i > 0 && static_cast<u64>(mem_free_[i - 1].addr) + mem_free_[i - 1].size == mem_free_[i].addr)
	{
		mem_free_[i - 1].size += mem_free_[i].size;
		mem_free_.erase(mem_free_.begin() + static_cast<std::ptrdiff_t>(i));
		i--;
	}
	while (i + 1 < mem_free_.size() &&
	       static_cast<u64>(mem_free_[i].addr) + mem_free_[i].size == mem_free_[i + 1].addr)
	{
		mem_free_[i].size += mem_free_[i + 1].size;
		mem_free_.erase(mem_free_.begin() + static_cast<std::ptrdiff_t>(i + 1));
	}
	return true;
}

DispatchResult PpuKernel::handle_spu_initialize(ppu::PpuState& s)
{
	// sys_spu_initialize(u32 max_usable_spu, u32 max_raw_spu)
	// rpcs3: max_raw > 5 is EINVAL; there is exactly one SPU group in a process
	// and none exist here, so no initialized limit is ever un-grantable and the
	// call always succeeds, storing max_raw (max_usable is hardcoded to 6).
	const u32 max_raw = static_cast<u32>(s.gpr[4]);
	if (max_raw > kSpuMaxRawLimit)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	spu_max_raw_ = max_raw;
	spu_initialized_ = true;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_create(ppu::PpuState& s)
{
	// sys_raw_spu_create(u32* id, void* attr)
	// rpcs3: EAGAIN when raw spus are disabled (max_raw == 0 / never
	// initialized) or the total raw-spu cap (5) is reached; otherwise the free
	// slot index is handed out as the id and the attr is ignored.
	if (!spu_initialized_ || spu_max_raw_ == 0 || live_raw_spu_count() >= kRawSpuSlotCount)
	{
		s.gpr[3] = kCellEagain;
		return DispatchResult::Continue;
	}
	const u32 out = static_cast<u32>(s.gpr[3]);
	if (out == 0 || !s.mem.valid(out, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u32 slot = 0;
	s32 reuse = -1;
	while (slot < kRawSpuSlotCount)
	{
		bool used = false;
		for (const KernelSpu& spu : spus_)
		{
			if (spu.alive && !spu.isolated && spu.id == slot)
			{
				used = true;
				break;
			}
		}
		if (!used)
		{
			// Reuse a dead entry with this id in place when available so slot
			// reuse does not grow the vector beyond the slot count.
			for (std::size_t j = 0; j < spus_.size(); j++)
			{
				if (!spus_[j].alive && spus_[j].id == slot)
				{
					reuse = static_cast<s32>(j);
					break;
				}
			}
			break;
		}
		slot++;
	}
	KernelSpu spu;
	spu.id = slot;
	spu.alive = true;

	// Attach the RawSPU to the guest's window under its own id. This is what
	// makes the id mean something: the guest now reaches this SPU's registers at
	// RAW_SPU_BASE_ADDR + RAW_SPU_OFFSET * slot, which is the same address
	// rpcs3 gives the RawSPUThread it creates here.
	//
	// The SPU's MFC proxy and DMA share the PPU's address space, so the state is
	// pointed at the caller's MemorySpace rather than given one of its own; that
	// is what lets a guest DMA into an SPU with a plain main-memory EA.
	spu.state = std::make_unique<spu::SpuState>();
	spu.state->attach_memory(&s.mem);
	spu.state->reset_dec(guest_time_ns_);
	spu.regs = std::make_unique<spu::SpuControlRegisters>(*spu.state, slot);
	spu.mmio_mem = &s.mem;
	s.mem.attach_mmio(slot, spu.regs.get());
	// The register window is half the slot; the other half is the local store,
	// which upstream maps into the guest VM when the RawSPU is created. Give the
	// slot that mapping too, so a PPU lwz/stw at RAW_SPU_BASE_ADDR + 0x100000 *
	// slot reaches the SPU's LS instead of faulting.
	s.mem.attach_local_store(slot, spu.state->ls.data.data());

	write_be_u32(s, out, slot);
	s.gpr[3] = kCellOk;
	if (reuse >= 0)
	{
		// The reused entry is already detached (destroy released it, or
		// reset_run_state did), so overwriting it here drops nothing live.
		KernelSpu& dst = spus_[static_cast<std::size_t>(reuse)];
		release_spu(dst);
		dst = std::move(spu);
	}
	else
	{
		spus_.push_back(std::move(spu));
	}
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_destroy(ppu::PpuState& s)
{
	// sys_raw_spu_destroy(u32 id)
	// rpcs3 tears down the spu's class interrupt tags (and any bound handler
	// threads) together with the raw spu; unknown ids are ESRCH.
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSpu& spu = spus_[static_cast<std::size_t>(i)];
	for (const u32 tag_id : spu.tag)
	{
		if (tag_id == 0)
		{
			continue;
		}
		const s32 ti = find_int_tag(tag_id);
		if (ti < 0)
		{
			continue;
		}
		KernelIntTag& tag = int_tags_[static_cast<std::size_t>(ti)];
		if (tag.handler != 0)
		{
			const s32 si = find_int_serv(tag.handler);
			if (si >= 0)
			{
				KernelIntServ& serv = int_servs_[static_cast<std::size_t>(si)];
				const s32 thi = find_thread(serv.thread);
				if (thi >= 0)
				{
					threads_[static_cast<std::size_t>(thi)].interrupt_thread = false;
				}
				serv.alive = false;
			}
			tag.handler = 0;
		}
		tag.alive = false;
	}
	// rpcs3 destroys the RawSPUThread here, which takes its register window with
	// it: a guest holding the old id can no longer reach it. Detaching is the
	// observable half of that, and it is not automatic -- MemorySpace keeps a bare
	// pointer to the device until told otherwise.
	release_spu(spu);
	spu.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_create_interrupt_tag(ppu::PpuState& s)
{
	// sys_raw_spu_create_interrupt_tag(u32 id, u32 class_id, u32 hwthread,
	//                                  u32* intrtag)
	// rpcs3: class must be 0 or 2 (EINVAL), the spu must exist (ESRCH), each
	// class gets at most one tag (EAGAIN), and tags come from the same interrupt
	// tag pool as sys_interrupt_tag_create.
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSpu& spu = spus_[static_cast<std::size_t>(i)];
	if (spu.tag[static_cast<std::size_t>(ci)] != 0)
	{
		s.gpr[3] = kCellEagain;
		return DispatchResult::Continue;
	}
	const u32 out = static_cast<u32>(s.gpr[6]);
	if (out == 0 || !s.mem.valid(out, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	KernelIntTag tag;
	tag.alive = true;
	tag.id = next_sync_id_++;
	write_be_u32(s, out, tag.id);
	s.gpr[3] = kCellOk;
	spu.tag[static_cast<std::size_t>(ci)] = tag.id;
	int_tags_.push_back(std::move(tag));
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_set_int_mask(ppu::PpuState& s)
{
	// sys_raw_spu_set_int_mask(u32 id, u32 class_id, u64 mask)
	// rpcs3: class EINVAL, unknown spu ESRCH, else the class mask is replaced.
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSpu& spu = spus_[static_cast<std::size_t>(i)];
	spu.mask[static_cast<std::size_t>(ci)] = s.gpr[5];
	if (spu.state)
	{
		spu.state->int_mask[static_cast<std::size_t>(ci)] = s.gpr[5];
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_get_int_mask(ppu::PpuState& s)
{
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 out = static_cast<u32>(s.gpr[5]);
	if (!write_be_u64(s, out, spus_[static_cast<std::size_t>(i)].mask[static_cast<std::size_t>(ci)]))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_set_int_stat(ppu::PpuState& s)
{
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSpu& spu = spus_[static_cast<std::size_t>(i)];
	if (spu.state)
	{
		spu.state->clear_class_int_stat(static_cast<u32>(ci), s.gpr[5]);
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_get_int_stat(ppu::PpuState& s)
{
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const KernelSpu& spu = spus_[static_cast<std::size_t>(i)];
	const u64 stat = spu.state ? spu.state->int_stat[static_cast<std::size_t>(ci)] : 0;
	const u32 out = static_cast<u32>(s.gpr[5]);
	if (!write_be_u64(s, out, stat))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_read_puint_mb(ppu::PpuState& s)
{
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelSpu& spu = spus_[static_cast<std::size_t>(i)];
	u32 value = 0;
	if (spu.state)
	{
		spu.state->pop_out_intr_mailbox(value);
	}
	const u32 out = static_cast<u32>(s.gpr[4]);
	if (!write_be_u32(s, out, value))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_set_spu_cfg(ppu::PpuState& s)
{
	const u32 value = static_cast<u32>(s.gpr[4]);
	if (value > 3)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0 || spus_[static_cast<std::size_t>(i)].isolated ||
	    !spus_[static_cast<std::size_t>(i)].state)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	spus_[static_cast<std::size_t>(i)].state->snr_config = value;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_raw_spu_get_spu_cfg(ppu::PpuState& s)
{
	const s32 i = find_raw_spu(static_cast<u32>(s.gpr[3]));
	if (i < 0 || spus_[static_cast<std::size_t>(i)].isolated ||
	    !spus_[static_cast<std::size_t>(i)].state)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 value = static_cast<u32>(spus_[static_cast<std::size_t>(i)].state->snr_config);
	const u32 out = static_cast<u32>(s.gpr[4]);
	if (!write_be_u32(s, out, value))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_spu_thread_set_argument(ppu::PpuState& s)
{
	// sys_spu_thread_set_argument(u32 id, sys_spu_thread_argument* arg)
	// No spu threads or groups exist in CellForge, so any id is ESRCH, exactly
	// like rpcs3's lookup of a nonexistent spu thread.
	s.gpr[3] = kCellEsrch;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_spu_thread_group_start_on_exit(ppu::PpuState& s)
{
	// sys_spu_thread_group_start_on_exit(u32 id): rpcs3 registers a null_func
	// for this id, which logs one line and returns CELL_OK without acting.
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_spu_unsupported(ppu::PpuState& s)
{
	// Unused syscall id (rpcs3 `uns_func`): logs and returns CELL_ENOSYS.
	s.gpr[3] = kCellEnosys;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_trace_stub(ppu::PpuState& s)
{
	// sys_trace_* (62-69): the kernel trace facility exists only on DECR/DEX
	// debug consoles and is absent from retail CEX. CellForge targets the
	// user-facing surface, so the whole family is a stub: dispatchable but
	// returning CELL_ENOSYS (the same "feature not implemented" rpcs3's
	// `uns_func` yields). The current thread, if any, is left untouched.
	s.gpr[3] = kCellEnosys;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_dbg_stub(ppu::PpuState& s)
{
	// Debug exception handler syscall (988/0x3DC): stubbed for retail compatibility.
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_isolated_spu_create_interrupt_tag(ppu::PpuState& s)
{
	// sys_isolated_spu_create_interrupt_tag(u32 id, u32 class_id, u32 hwthread,
	//                                       u32* intrtag) (ROOT context)
	// rpcs3 accepts only isolated-type spus, which require sys_isolated_spu_create
	// (not in scope), so after the class check any id is ESRCH.
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEsrch;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_isolated_spu_set_int_mask(ppu::PpuState& s)
{
	// sys_isolated_spu_set_int_mask(u32 id, u32 class_id, u64 mask) (ROOT context)
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	if (ci < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEsrch;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_isolated_spu_get_int_mask(ppu::PpuState& s)
{
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	s.gpr[3] = ci < 0 ? kCellEinval : kCellEsrch;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_isolated_spu_set_int_stat(ppu::PpuState& s)
{
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	s.gpr[3] = ci < 0 ? kCellEinval : kCellEsrch;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_isolated_spu_get_int_stat(ppu::PpuState& s)
{
	const s32 ci = spu_class_slot(static_cast<u32>(s.gpr[4]));
	s.gpr[3] = ci < 0 ? kCellEinval : kCellEsrch;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_isolated_spu_read_puint_mb(ppu::PpuState& s)
{
	s.gpr[3] = kCellEsrch;
	return DispatchResult::Continue;
}

// ---- Slice Y: sys_vm virtual memory (RPCS3 sys_vm.cpp) ---------------------

DispatchResult PpuKernel::handle_vm_memory_map(ppu::PpuState& s)
{
	// sys_vm_memory_map(vsize, psize, cid, flag, policy, addr*): maps a
	// virtual-memory region into the caller's address spacecommona. Mirrors the
	// alignment contract in RPCS3 (vsize 32MiB-multiple, psize 64KiB-multiple).
	const u64 vsize = s.gpr[4];
	const u64 psize = s.gpr[5];
	const u32 addr_ptr = static_cast<u32>(s.gpr[9]);

	if (vsize == 0 || (vsize & 0x1ffffffu) != 0 || psize == 0 || (psize & 0xffffu) != 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (addr_ptr == 0 || !s.mem.valid(addr_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 region = static_cast<u32>(vm_next_ea_);
	vm_next_ea_ += static_cast<u32>(vsize);
	write_be_u32(s, addr_ptr, region);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_unmap(ppu::PpuState& s)
{
	// sys_vm_unmap(addr): unmaps a previously mapped region.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	if (addr == 0 || !s.mem.valid(addr, 4))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_append_memory(ppu::PpuState& s)
{
	// sys_vm_append_memory(addr, size): appends physical memory to a region.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_return_memory(ppu::PpuState& s)
{
	// sys_vm_return_memory(addr, size): returns physical memory from a region.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_lock(ppu::PpuState& s)
{
	// sys_vm_lock(addr, size): locks a region so its pages stay resident.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_unlock(ppu::PpuState& s)
{
	// sys_vm_unlock(addr, size): releases a region lock.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_touch(ppu::PpuState& s)
{
	// sys_vm_touch(addr, size): touches pages of a region (no-op here).
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_flush(ppu::PpuState& s)
{
	// sys_vm_flush(addr, size): flushes a region to its backing store.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_invalidate(ppu::PpuState& s)
{
	// sys_vm_invalidate(addr, size): invalidates a region's pages.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_store(ppu::PpuState& s)
{
	// sys_vm_store(addr, size): stores a region (no-op here).
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_sync(ppu::PpuState& s)
{
	// sys_vm_sync(addr, size): syncs a region to its backing store.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u64 size = s.gpr[5];
	if (addr == 0 || size == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_test(ppu::PpuState& s)
{
	// sys_vm_test(addr, result*): writes the region's status word.
	const u32 addr = static_cast<u32>(s.gpr[4]);
	const u32 result_ptr = static_cast<u32>(s.gpr[5]);
	if (addr == 0 || result_ptr == 0 || !s.mem.valid(result_ptr, 4))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	write_be_u32(s, result_ptr, 0); // not touched / mapped
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_get_statistics(ppu::PpuState& s)
{
	// sys_vm_get_statistics(vm_statistics* stat): fills a statistics struct.
	const u32 stat_ptr = static_cast<u32>(s.gpr[4]);
	if (stat_ptr == 0 || !s.mem.valid(stat_ptr, 40))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u8* dst = s.mem.ptr(stat_ptr);
	std::memset(dst, 0, 40);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_vm_memory_map_different(ppu::PpuState& s)
{
	// sys_vm_memory_map_different(vsize, psize, cid, flag, policy, addr*):
	// maps at a different address than a prior pointer (legacy "different" ABI).
	const u64 vsize = s.gpr[4];
	const u64 psize = s.gpr[5];
	const u32 addr_ptr = static_cast<u32>(s.gpr[9]);
	if (vsize == 0 || (vsize & 0x1ffffffu) != 0 || psize == 0 || (psize & 0xffffu) != 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (addr_ptr == 0 || !s.mem.valid(addr_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 region = static_cast<u32>(vm_next_ea_);
	vm_next_ea_ += static_cast<u32>(vsize);
	write_be_u32(s, addr_ptr, region);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice K: process & thread introspection (RPCS3 sys_process.cpp) ----

DispatchResult PpuKernel::handle_process_getppid(ppu::PpuState& s)
{
	// sys_process_getppid() -> u32. Returns the parent pid of the executing
	// thread's process; the root process has no parent (0), and children
	// report the pid of the process that spawned them (slice 21+).
	const u32 proc_pid = current_pid();
	const s32 idx = find_process(proc_pid);
	s.gpr[3] = idx >= 0 ? processes_[static_cast<std::size_t>(idx)].parent_pid : 0;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_get_sdk_version(ppu::PpuState& s)
{
	// sys_process_get_sdk_version(u32 pid, s32* sdk_version): writes the
	// process SDK version; `pid` is accepted but ignored (RPCS3 does the same).
	const u32 version_ea = static_cast<u32>(s.gpr[4]);
	if (version_ea == 0 || !s.mem.valid(version_ea, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u32(s, version_ea, process_sdk_version_);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_get_paramsfo(ppu::PpuState& s)
{
	// _sys_process_get_paramsfo(u8* buffer): snapshots the host title id into
	// a 0x40-byte buffer with the string at offset 1 (rpcs3 contract). With no
	// configured title the syscall reports CELL_ENOENT without touching the
	// buffer.
	const u32 buf = static_cast<u32>(s.gpr[3]);
	if (buf == 0 || !s.mem.valid(buf, 0x40))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (title_id_.empty())
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	std::memset(s.mem.ptr(buf), 0, 0x40);
	std::memcpy(s.mem.ptr(buf) + 1, title_id_.c_str(), std::min<std::size_t>(title_id_.size(), 9));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_get_ppu_guid(ppu::PpuState& s)
{
	// sys_process_get_ppu_guid(u64* guid): CellForge contract (RPCS3 NULL_FUNC).
	// Every CellForge process shares one address space, so the meaningful
	// identity is its pid; that is what the syscall reports.
	const u32 guid_ea = static_cast<u32>(s.gpr[3]);
	if (guid_ea == 0 || !s.mem.valid(guid_ea, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u64(s, guid_ea, current_pid());
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_spawn(ppu::PpuState& s)
{
	// _sys_process_spawn(u32* pid_out, s32 prio, u64 flags, void* stack,
	//                     u32 stack_size, u64 unk1, u64 unk2):
	// CellForge contract (RPCS3 leaves this syscall unimplemented): spawns a
	// child process from the host-registered spawn image (set_spawn_image),
	// loaded into the shared address space -- the RPCS3 single-vm model, where
	// every process shares one MemorySpace and scheduler pass. `pid_out`
	// receives the new pid; on success the child's primary thread reaches the
	// loaded entry on a fresh primary stack. `flags`/`stack`/`stack_size` are
	// accepted and ignored (per-process stacks need a memory model CellForge
	// does not have).
	const u32 pid_out = static_cast<u32>(s.gpr[3]);
	const s32 prio = static_cast<s32>(static_cast<u32>(s.gpr[4]));

	if (pid_out == 0 || !s.mem.valid(pid_out, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (prio < static_cast<s32>(kThreadPriorityMin) || prio > static_cast<s32>(kThreadPriorityMax))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (spawn_image_.empty())
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}

	// A child primary stack is carved from the shared stack region like any
	// other thread's (checked before the pid is allocated so ENOMEM leaves no
	// allocator gap).
	const u64 base = stack_cur_ - kPrimaryStackSize;
	if (base < kStackRegionStart)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}

	// Load the child image into the shared address space and read its entry.
	ppu::PpuState image{s.mem};
	const ppu::PpuLoadResult load =
	    ppu::ppu_load_elf(image, spawn_image_.data(), spawn_image_.size());
	if (!load.ok)
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}

	const u32 child_pid = next_pid_++;

	// Out-params before `threads_` grows (push_back may reallocate `threads_`
	// and invalidate `s`; see handle_ppu_thread_create).
	write_be_u32(s, pid_out, child_pid);
	s.gpr[3] = kCellOk;

	// Process record first: the parent is the calling process.
	processes_.push_back(PpuProcess{child_pid, current_pid(), true, 0, spawn_image_name_});

	const u32 tid = next_tid_++;
	PpuVirtualThread child{s.mem};
	child.id = tid;
	child.pid = child_pid;
	child.priority = static_cast<u32>(prio);
	child.primary = true; // a spawned process's root thread
	child.stack_base = base;
	child.stack_size = kPrimaryStackSize;
	const std::string& nm = spawn_image_name_;
	std::strncpy(child.name.data(), nm.empty() ? "spawn" : nm.c_str(), child.name.size() - 1);
	child.ctx.gpr[1] = base + kPrimaryStackSize;
	child.ctx.nia = load.entry;

	const u32 idx = static_cast<u32>(threads_.size());
	threads_.push_back(std::move(child));
	ready_.push_back(idx);
	stack_cur_ = base;

	// One-shot: the image is exhausted by this spawn.
	spawn_image_.clear();
	spawn_image_name_.clear();

	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_wait_for_child(ppu::PpuState& s)
{
	// sys_process_wait_for_child(u32 pid, u64* status, u32 unk):
	// CellForge contract (RPCS3 leaves this stubbed): blocks the calling
	// thread until its child process record dies, then writes the child's
	// exit status. The caller must be the child's parent; a nonexistent pid is
	// ESRCH, a non-child is EPERM. `status` may be nulled to wait without
	// reading a result. The wakeup happens in mark_process_exited, which
	// resumes the waiter at the sc word with gpr[3]=CELL_OK (mirroring an
	// rpcs3-style thread join).
	const u32 child_pid = static_cast<u32>(s.gpr[3]);
	const u32 status_ea = static_cast<u32>(s.gpr[4]);

	const s32 idx = find_process(child_pid);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	// Only a parent waits on its child (and a process cannot wait on itself:
	// a record's parent_pid never equals its own pid).
	if (processes_[static_cast<std::size_t>(idx)].parent_pid != current_pid())
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	if (status_ea != 0 && !s.mem.valid(status_ea, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	const PpuProcess& child = processes_[static_cast<std::size_t>(idx)];
	if (!child.alive)
	{
		// Already exited: report immediately.
		s.gpr[3] = status_ea == 0
		               ? kCellOk
		               : (write_be_u64(s, status_ea,
		                               static_cast<u64>(static_cast<s64>(child.exit_status)))
		                          ? kCellOk
		                          : kCellEfault);
		return DispatchResult::Continue;
	}

	// Child still running: park the caller until it dies.
	threads_[current_].wait_child_active = true;
	threads_[current_].wait_child_pid = child_pid;
	threads_[current_].wait_status_ea = status_ea;
	return DispatchResult::Blocked;
}

DispatchResult PpuKernel::handle_process_detach_child(ppu::PpuState& s)
{
	// sys_process_detach_child(u64 unk): DBG-gated in rpcs3 and a stub that
	// returns CELL_OK. CellForge's wait_for_child keeps observing children, so
	// the observable contract matches the stub ("nothing changes").
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_kill(ppu::PpuState& s)
{
	// sys_process_kill(u32 pid): rpcs3 logs `.todo` and returns CELL_OK without
	// touching the target; mirrored as-is (a no-op, the caller keeps running).
	static_cast<void>(static_cast<u32>(s.gpr[3]));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_wait_for_child2(ppu::PpuState& s)
{
	// sys_process_wait_for_child2(6 unks): DBG-only in rpcs3 and a stub that
	// returns CELL_OK; mirrored as-is.
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_is_spu_lock_line_reservation_address(ppu::PpuState& s)
{
	// sys_process_is_spu_lock_line_reservation_address(u32 addr, u64 flags):
	// mirrors rpcs3's `process_is_spu_lock_line_reservation_address`: flags must
	// be non-zero and a subset of the SPU access rights, then the address' top
	// nibble selects its region. CellForge has no sys_vm window, so unmapped
	// top-nibbles report EINVAL like rpcs3's address-lookup failure (which
	// throws without a vm region).
	const u32 addr = static_cast<u32>(s.gpr[3]);
	const u64 flags = s.gpr[4];
	const u64 okflags = kSysMemAccessRightSpuThr | kSysMemAccessRightRawSpu;
	if (flags == 0 || (flags & ~okflags) != 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	switch (addr >> 28)
	{
	case 0x0: // main memory
	case 0x1: // main memory
	case 0x2: // user / sys_memory
	case 0xc: // rsx local memory
	case 0xe: // raw/spu MMIO window
		break;
	case 0xf: // private SPU MMIO: never accessible to raw SPU threads
		if ((flags & kSysMemAccessRightRawSpu) != 0)
		{
			s.gpr[3] = kCellEperm;
			return DispatchResult::Continue;
		}
		// Beyond the bounded MMIO window there is no mapped region to reserve
		// a line in, so the lookup fails like an unmapped address.
		if (addr - kSpuPrivateMmioBase >= kSpuPrivateMmioWindow)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		break;
	case 0xd: // PPU stack area: never a lock-line region
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	default:  // 0x3-0xb: sys_vm in rpcs3, unmapped in CellForge's flat model
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_exit2(ppu::PpuState& s)
{
	// _sys_process_exit2(s32 status, sys_exit2_param* arg, u32 arg_size,
	//                    u32 arg4): the LV2 exitspawn host syscall that
	// sys_game_process_exitspawn(_2) funnel into (RPCS3 `lv2/sys_process.cpp`).
	// rpcs3 reads argv (then envp) from `arg->args` and either exits (no argv)
	// or reboots the console into argv[0]. CellForge models the reboot inside
	// the run: the target is resolved from the synthetic VFS (which survives,
	// like a real HDD) and reinstalled as a fresh primary process under the
	// kernel's own pid, so the run continues until the new program exits. A
	// missing or unloadable target reports CELL_ENOENT and the caller keeps
	// running -- the graceful analogue of rpcs3's boot failure, matching the
	// _sys_process_spawn ENOENT contract.
	const s32 status = static_cast<s32>(static_cast<u32>(s.gpr[3]));
	const u32 arg = static_cast<u32>(s.gpr[4]);
	const u32 arg_size = static_cast<u32>(s.gpr[5]);

	if (arg == 0 || !s.mem.valid(arg, kSysExit2ParamSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (arg_size < kSysExit2ParamSize)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	// sys_exit2_param.args (+0x28): u64 EA of a NUL-terminated array of u64
	// guest pointers. May be NULL in practice (rpcs3 guards it likewise).
	const u64 args_ea64 = read_be_u64(s, arg + 0x28);
	const u32 args_ea = static_cast<u32>(args_ea64);
	if (args_ea64 == 0)
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	std::vector<std::string> argv;
	std::vector<std::string> envp;
	u32 cur = args_ea;
	std::size_t total = 0;
	// Reads argv then envp from the same pointer table (rpcs3 reads the two
	// lists back to back). A block over the cap rejects the call rather than
	// walking a corrupt table forever. `tolerant` marks the envp pass: a guest
	// that only laid out argv has the argv string's own bytes sitting where
	// envp would start, so an unreadable entry there just ends the list
	// instead of failing the whole call.
	auto read_string_array = [&](std::vector<std::string>& out, bool tolerant) -> bool
	{
		for (;;)
		{
			if (!s.mem.valid(cur, 8))
			{
				return tolerant;
			}
			const u64 ptr = read_be_u64(s, cur);
			cur += 8;
			if (ptr == 0)
			{
				return true;
			}
			if (total >= kExit2MaxArgs)
			{
				return false;
			}
			std::string str;
			if (!read_guest_cstr(s, static_cast<u32>(ptr), str))
			{
				return tolerant;
			}
			total++;
			out.push_back(std::move(str));
		}
	};
	if (!read_string_array(argv, false) || !read_string_array(envp, true))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	if (argv.empty())
	{
		// No boot target: exactly `_sys_process_exit(status)`.
		return syscall_process_exit(*this, s);
	}

	// Resolve argv[0] against the synthetic VFS and copy its bytes out; the
	// tables are about to be rebuilt below.
	const s32 fi = find_fs_file(argv[0]);
	if (fi < 0)
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	if (!materialize_fs_file(static_cast<std::size_t>(fi)))
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	const std::vector<u8> image = fs_files_[static_cast<std::size_t>(fi)].data;
	if (image.empty())
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}

	// Validate + load the new image into the shared space before the old
	// program is torn down (its argv lives in the memory being replaced).
	ppu::PpuState probe{s.mem};
	const ppu::PpuLoadResult load = ppu::ppu_load_elf(probe, image.data(), image.size());
	if (!load.ok)
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}

	// Survives the teardown below: `threads_` owns `s`, and this handler must
	// not touch `s` again after the reset.
	memory::MemorySpace& mem = s.mem;
	const std::string target = argv[0];

	// The console reboots into the new program: every kernel table is fresh
	// (no open handles survive), but the synthetic VFS -- the "HDD" -- and the
	// virtual clock persist.
	reset_run_state();
	reset_fs_descriptors();

	PpuVirtualThread primary{mem};
	primary.id = 0;
	primary.pid = pid_;
	primary.priority = kDefaultThreadPriority;
	primary.primary = true;
	primary.stack_base = kStackRegionEnd - kPrimaryStackSize;
	primary.stack_size = kPrimaryStackSize;
	const std::size_t slash = target.find_last_of('/');
	const std::string_view base = slash == std::string::npos
	                                      ? std::string_view(target)
	                                      : std::string_view(target).substr(slash + 1);
	std::strncpy(primary.name.data(), std::string(base).c_str(), primary.name.size() - 1);
	primary.ctx.gpr[1] = kStackRegionEnd;
	primary.ctx.nia = load.entry;
	stack_cur_ = primary.stack_base;

	// `processes_` was rebuilt by reset_run_state: the root record now reflects
	// the freshly booted image.
	processes_[0].image = target;

	threads_.push_back(std::move(primary));
	ready_.push_back(0);
	current_ = 0;

	return DispatchResult::Reboot;
}

DispatchResult PpuKernel::handle_process_get_status(ppu::PpuState& s)
{
	// sys_process_get_status(u64 unk): process is always running.
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_get_number_of_object(ppu::PpuState& s)
{
	// sys_process_get_number_of_object(u32 object, u32* nump): counts live
	// objects of a SYS_*_OBJECT type. Types CellForge does not model report 0
	// (RPCS3 counts empty idm sets), unknown types are EINVAL.
	const u32 nump = static_cast<u32>(s.gpr[4]);
	if (nump == 0 || !s.mem.valid(nump, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u32 n = 0;
	switch (s.gpr[3])
	{
	case kSysMutexObject:             n = alive_like(mutexes_); break;
	case kSysCondObject:              n = alive_like(conds_); break;
	case kSysRwlockObject:            n = alive_like(rwlocks_); break;
	case kSysIntrTagObject:           n = alive_like(int_tags_); break;
	case kSysIntrServiceHandleObject: n = alive_like(int_servs_); break;
	case kSysEventQueueObject:        n = alive_like(event_queues_); break;
	case kSysEventPortObject:         n = alive_like(event_ports_); break;
	case kSysLwmutexObject:           n = alive_like(lwmutexes_); break;
	case kSysTimerObject:             n = alive_like(timers_); break;
	case kSysSemaObject:              n = alive_like(semaphores_); break;
	case kSysEventFlagObject:         n = alive_like(event_flags_); break;
	case kSysPrxObject:               n = alive_like(prx_modules_); break;
	case kSysLwcondObject:            n = alive_like(lwconds_); break;
	case kSysMemObject:               // memory container
	case kSysTraceObject:             // trace
	case kSysSpuImageObject:          // spu image
	case kSysSpuPortObject:           // spu port
	case kSysOverlayObject:           // overlay
	case kSysFsFdObject:              // file descriptor
		break;
	default:
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	write_be_u32(s, nump, n);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_process_get_id(ppu::PpuState& s)
{
	// sys_process_get_id(u32 object, u32* buffer, u32 size, u32* set_size):
	// writes up to `size` live object ids (ascending) to `buffer` and reports
	// how many (RPCS3 `process_get_id`). SYS_SPUPORT_OBJECT is rejected before
	// the table walk; SYS_TRACE_OBJECT throws in RPCS3, mapped to EINVAL here.
	const u32 object = static_cast<u32>(s.gpr[3]);
	if (object == kSysSpuPortObject || object == kSysTraceObject)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const u32 buffer = static_cast<u32>(s.gpr[4]);
	const u32 size = static_cast<u32>(s.gpr[5]);
	const u32 set_size = static_cast<u32>(s.gpr[6]);

	std::vector<u32> ids;
	switch (object)
	{
	case kSysMutexObject:             collect_alive_ids(mutexes_, ids); break;
	case kSysCondObject:              collect_alive_ids(conds_, ids); break;
	case kSysRwlockObject:            collect_alive_ids(rwlocks_, ids); break;
	case kSysIntrTagObject:           collect_alive_ids(int_tags_, ids); break;
	case kSysIntrServiceHandleObject: collect_alive_ids(int_servs_, ids); break;
	case kSysEventQueueObject:        collect_alive_ids(event_queues_, ids); break;
	case kSysEventPortObject:         collect_alive_ids(event_ports_, ids); break;
	case kSysLwmutexObject:           collect_alive_ids(lwmutexes_, ids); break;
	case kSysTimerObject:             collect_alive_ids(timers_, ids); break;
	case kSysSemaObject:              collect_alive_ids(semaphores_, ids); break;
	case kSysEventFlagObject:         collect_alive_ids(event_flags_, ids); break;
	case kSysPrxObject:               collect_alive_ids(prx_modules_, ids); break;
	case kSysLwcondObject:            collect_alive_ids(lwconds_, ids); break;
	case kSysMemObject:               // non-modeled tables are empty
	case kSysSpuImageObject:
	case kSysOverlayObject:
	case kSysFsFdObject:
		break;
	default:
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	// RPCS3 caps the copy at `max(size, 1)` (negative/zero -> one entry).
	const u32 limit = static_cast<u32>(std::max<s32>(static_cast<s32>(size), 1));
	const u32 written = (ids.size() < limit) ? static_cast<u32>(ids.size()) : limit;
	if (set_size == 0 || !s.mem.valid(set_size, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (written != 0 && (buffer == 0 || !s.mem.valid(buffer, written * 4u)))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	for (u32 i = 0; i < written; i++)
	{
		write_be_u32(s, buffer + i * 4u, ids[i]);
	}
	write_be_u32(s, set_size, written);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_set_priority(ppu::PpuState& s)
{
	// sys_ppu_thread_set_priority(u32 thread_id, s32 prio): RPCS3 rejects
	// priorities outside [0, 3071] (the debug-context floor of -512 does not
	// apply here). The scheduler rescans `ready_` each pick, so mutating the
	// stored priority reorders runnable threads on the next slice.
	const s32 prio = static_cast<s32>(s.gpr[4]);
	if (prio < kThreadPriorityMin || prio > kThreadPriorityMax)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 idx = find_thread(static_cast<u32>(s.gpr[3]));
	if (idx < 0 || threads_[static_cast<std::size_t>(idx)].exited)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	threads_[static_cast<std::size_t>(idx)].priority = static_cast<u32>(prio);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_get_priority(ppu::PpuState& s)
{
	// sys_ppu_thread_get_priority(u32 thread_id, s32* priop).
	const u32 priop = static_cast<u32>(s.gpr[4]);
	if (priop == 0 || !s.mem.valid(priop, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 idx = find_thread(static_cast<u32>(s.gpr[3]));
	if (idx < 0 || threads_[static_cast<std::size_t>(idx)].exited)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	write_be_u32(s, priop, threads_[static_cast<std::size_t>(idx)].priority);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_get_stack_information(ppu::PpuState& s)
{
	// sys_ppu_thread_get_stack_information(sys_ppu_thread_stack_t* sp): writes
	// { u32 pst_addr; u32 pst_size; } for the CALLING thread (no id argument).
	const u32 sp = static_cast<u32>(s.gpr[3]);
	if (sp == 0 || !s.mem.valid(sp, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const PpuVirtualThread& t = threads_[current_];
	write_be_u32(s, sp, static_cast<u32>(t.stack_base));
	write_be_u32(s, sp + 4, static_cast<u32>(t.stack_size));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_get_join_state(ppu::PpuState& s)
{
	// sys_ppu_thread_get_join_state(s32* isjoinable): "isjoinable" is set to 1
	// if the CALLING thread is in the JOINABLE state (created joinable, not yet
	// detached/joined), otherwise 0. Detach is idempotent, so an already
	// detached thread reports 0. Follows RPCS3: EFAULT if isjoinable is invalid.
	const u32 isjoinable = static_cast<u32>(s.gpr[3]);
	if (isjoinable == 0 || !s.mem.valid(isjoinable, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const PpuVirtualThread& t = threads_[current_];
	write_be_u32(s, isjoinable, t.joinable ? 1u : 0u);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// Forward declaration: `read_guest_name` is a file-local helper defined below
// the rename handler but referenced from it (and from the create/join-name
// lookups), so the compiler needs to know its signature up front.
static bool read_guest_name(ppu::PpuState& s, u32 addr, std::string& out);

DispatchResult PpuKernel::handle_ppu_thread_rename(ppu::PpuState& s)
{
	// sys_ppu_thread_rename(u32 thread_id, const char* name): renames an
	// existing, non-exited thread; bounded read of name (at most 27 chars, like
	// RPCS3's c_max_ppu_name_size-1) and stored in the thread's name buffer.
	// ESRCH if not found, EFAULT if name invalid.
	const u32 thread_id = static_cast<u32>(s.gpr[3]);
	const s32 idx = find_thread(thread_id);
	if (idx < 0 || threads_[static_cast<std::size_t>(idx)].exited)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const u32 name = static_cast<u32>(s.gpr[4]);
	std::string guest_name;
	if (!read_guest_name(s, name, guest_name))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::array<char, 32>& dst = threads_[static_cast<std::size_t>(idx)].name;
	dst.fill('\0');
	std::strncpy(dst.data(), guest_name.c_str(), dst.size() - 1);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_recover_page_fault(ppu::PpuState& s)
{
	// sys_ppu_thread_recover_page_fault(u32 thread_id): resumes a thread
	// suspended by a page fault. CellForge never suspends threads on page
	// faults (no memory-mapper machinery), so a live non-exited thread always
	// reports success (nothing to do); missing thread -> ESRCH.
	const u32 thread_id = static_cast<u32>(s.gpr[3]);
	const s32 idx = find_thread(thread_id);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_ppu_thread_get_page_fault_context(ppu::PpuState& s)
{
	// sys_ppu_thread_get_page_fault_context(u32 thread_id,
	// sys_ppu_thread_icontext_t* ctxt): captures the interrupted register
	// context of a thread suspended by a page fault. CellForge suspends
	// nothing, so a valid thread reports EINVAL (no page-fault context);
	// missing thread -> ESRCH.
	const u32 thread_id = static_cast<u32>(s.gpr[3]);
	const s32 idx = find_thread(thread_id);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEinval;
	return DispatchResult::Continue;
}

// ---- Slice L: user memory (RPCS3 sys_memory.cpp) ----

DispatchResult PpuKernel::handle_memory_container_create(ppu::PpuState& s)
{
	// sys_memory_container_create(u32* cid, u64 size): rounds `size` down to a
	// 1 MiB multiple, reserves it from the default container, and returns a new
	// container id (0x3F000000 + n).
	const u32 cid_ptr = static_cast<u32>(s.gpr[3]);
	if (cid_ptr == 0 || !s.mem.valid(cid_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u64 size = s.gpr[4] & ~0xfffffull; // round down to 1 MiB granularity
	if (size == 0)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	if (!budget_take(size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	// Container table full: RPCS3 idm::make fails after the budget is taken.
	if (mem_containers_.size() >= kMemContainerMax)
	{
		budget_refund(size);
		s.gpr[3] = kCellEagain;
		return DispatchResult::Continue;
	}
	const u32 id = kMemContainerIdBase + static_cast<u32>(mem_containers_.size());
	mem_containers_.push_back(KernelMemContainer{id, static_cast<u32>(size)});
	write_be_u32(s, cid_ptr, id);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_allocate(ppu::PpuState& s)
{
	// sys_memory_allocate(u64 size, u64 flags, u32* alloc_addr): 64K/1M-aligned
	// user allocation charged to the default container. Ordering mirrors RPCS3:
	// budget first, address-map second, the out-param last (a bad out-param
	// still momentarily allocates and is freed via the normal path).
	const u64 size = s.gpr[3];
	const u64 flags = s.gpr[4];
	const u32 addr_ptr = static_cast<u32>(s.gpr[5]);

	if (size == 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	const u32 align = flags == kSysMemPageSize1M ? 0x100000u :
	                  flags == kSysMemPageSize64K ? 0x10000u :
	                  flags == 0 ? 0x100000u : 0;
	if (align == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (size % align != 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (!budget_take(size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	const u32 addr = alloc_mem(size, align);
	if (addr == 0)
	{
		budget_refund(size);
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	if (addr_ptr == 0 || !s.mem.valid(addr_ptr, 4))
	{
		release_mem(addr); // full free path refunds the budget (RPCS3 sys_memory_free)
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u32(s, addr_ptr, addr);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_free(ppu::PpuState& s)
{
	// sys_memory_free(u32 addr): frees an allocation base and refunds its bytes
	// to the default container. Unknown or mid-allocation addresses are EINVAL
	// (RPCS3 asserts on an unregistered 64K page; EINVAL here).
	const u32 addr = static_cast<u32>(s.gpr[3]);
	if (!release_mem(addr))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_get_user_memory_size(ppu::PpuState& s)
{
	// sys_memory_get_user_memory_size(sys_memory_info_t* info): writes
	// total = default container minus other containers (RPCS3 subtracts each
	// created container's size) and available = default container minus use.
	const u32 info_ptr = static_cast<u32>(s.gpr[3]);
	if (info_ptr == 0 || !s.mem.valid(info_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u64 total = kDefaultUserMemorySize;
	for (const KernelMemContainer& ct : mem_containers_)
	{
		total -= ct.size;
	}
	const u64 avail = kDefaultUserMemorySize - mem_default_used_;
	write_be_u32(s, info_ptr, static_cast<u32>(total));
	write_be_u32(s, info_ptr + 4, static_cast<u32>(avail));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice W: user-memory containers & stat completion (RPCS3 sys_memory.cpp) ------
//
// Completes the sys_memory_* surface: container destroy / get_size /
// destroy_parent_with_childs, allocate_from_container, get_page_attribute and
// the todo/no-op stat and colored-allocation shims. Container-charged blocks
// record their container in KernelMemAlloc::cid so sys_memory_free refunds the
// right container (RPCS3's per-address container table). The DBG syscalls 341/
// 342 are handled by the 324/325 handlers via the dispatch table.

// Locates a user container by id. Returns the index or npos.
static std::size_t find_mem_container(const std::vector<KernelMemContainer>& cts, u32 cid)
{
	for (std::size_t i = 0; i < cts.size(); i++)
	{
		if (cts[i].id == cid)
		{
			return i;
		}
	}
	return std::string::npos;
}

DispatchResult PpuKernel::handle_memory_container_destroy(ppu::PpuState& s)
{
	// sys_memory_container_destroy(u32 cid): releases the container's reserved
	// bytes back to the default container. ESRCH when the id is unknown; EBUSY
	// while any memory is still charged to it (RPCS3: `used` must be zero).
	// Unlike RPCS3's idm::withdraw (which drops the entry even on EBUSY), the
	// container is left registered on failure so the caller can free its memory
	// and retry.
	const u32 cid = static_cast<u32>(s.gpr[3]);
	const std::size_t i = find_mem_container(mem_containers_, cid);
	if (i == std::string::npos)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	const KernelMemContainer& ct = mem_containers_[i];
	if (ct.used != 0)
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	budget_refund(ct.size); // return "physical memory" to the default container
	mem_containers_.erase(mem_containers_.begin() + static_cast<std::ptrdiff_t>(i));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_container_get_size(ppu::PpuState& s)
{
	// sys_memory_container_get_size(sys_memory_info_t* info, u32 cid): writes
	// {total, available} = {ct.size, ct.size - ct.used} (RPCS3 sys_memory_info_t
	// is two BE u32s).
	const u32 info_ptr = static_cast<u32>(s.gpr[3]);
	const u32 cid = static_cast<u32>(s.gpr[4]);
	const std::size_t i = find_mem_container(mem_containers_, cid);
	if (i == std::string::npos)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (info_ptr == 0 || !s.mem.valid(info_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const KernelMemContainer& ct = mem_containers_[i];
	write_be_u32(s, info_ptr, ct.size);
	write_be_u32(s, info_ptr + 4, static_cast<u32>(static_cast<u64>(ct.size) - ct.used));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_container_destroy_parent(ppu::PpuState& s)
{
	// sys_memory_container_destroy_parent_with_childs(u32 cid, u32 must_0, u32*
	// mc_child): EINVAL if must_0 is nonzero; child containers are only relevant
	// to multi-process, so a zero must_0 just destroys the parent (RPCS3).
	const u32 must_0 = static_cast<u32>(s.gpr[4]);
	if (must_0 != 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	s.gpr[3] = static_cast<u32>(s.gpr[3]); // fall through to destroy, preserving cid
	return handle_memory_container_destroy(s);
}

DispatchResult PpuKernel::handle_memory_allocate_from_container(ppu::PpuState& s)
{
	// sys_memory_allocate_from_container(u64 size, u32 cid, u64 flags, u32*
	// alloc_addr): identical validation to sys_memory_allocate but charged to
	// the named container. Ordering mirrors RPCS3: size/flag checks, container
	// lookup (ESRCH), take (ENOMEM), address carve (ENOMEM refunding), out-param
	// (a bad one deallocates via the normal path and is EFAULT).
	const u64 size = s.gpr[3];
	const u32 cid = static_cast<u32>(s.gpr[4]);
	const u64 flags = s.gpr[5];
	const u32 addr_ptr = static_cast<u32>(s.gpr[6]);

	if (size == 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	const u32 align = flags == kSysMemPageSize1M ? 0x100000u :
	                  flags == kSysMemPageSize64K ? 0x10000u :
	                  flags == 0 ? 0x100000u : 0;
	if (align == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (size % align != 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (find_mem_container(mem_containers_, cid) == std::string::npos)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (!mmap_shm_charge(cid, size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	const u32 addr = alloc_mem(size, align, cid);
	if (addr == 0)
	{
		mmap_shm_refund(cid, size);
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	if (addr_ptr == 0 || !s.mem.valid(addr_ptr, 4))
	{
		release_mem(addr); // full free path refunds the container
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u32(s, addr_ptr, addr);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_get_page_attribute(ppu::PpuState& s)
{
	// sys_memory_get_page_attribute(u32 addr, sys_page_attr_t* attr): fills the
	// 32-byte attr with {SYS_MEMORY_PROT_READ_WRITE, access_right, page_size,
	// 0}. Heap allocations report the granularity they were carved at and an
	// ANY access right; a thread stack reports a 4K page and PPU_THR (RPCS3's
	// stack fast path). Addresses in neither are EINVAL (RPCS3 EINVALs unknown
	// VM pages).
	const u32 addr = static_cast<u32>(s.gpr[3]);
	const u32 attr_ptr = static_cast<u32>(s.gpr[4]);
	if (attr_ptr == 0 || !s.mem.valid(attr_ptr, kSysPageAttrSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u64 access_right = kSysMemAccessRightAny;
	u32 page_size = 0;
	bool known = false;
	for (const KernelMemAlloc& a : mem_allocs_)
	{
		if (addr >= a.addr && addr < static_cast<u64>(a.addr) + a.size)
		{
			page_size = a.page_align;
			known = true;
			break;
		}
	}
	if (!known)
	{
		// Stack fast path (RPCS3 sys_memory_get_page_attribute).
		for (std::size_t t = 0; t < threads_.size(); t++)
		{
			const PpuVirtualThread& th = threads_[t];
			if (th.exited || th.stack_size == 0)
			{
				continue;
			}
			if (addr >= th.stack_base && addr < th.stack_base + th.stack_size)
			{
				access_right = kSysMemAccessRightPpuThr;
				page_size = 0x1000;
				known = true;
				break;
			}
		}
	}
	if (!known)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	write_be_u64(s, attr_ptr, kSysMemProtReadWrite);
	write_be_u64(s, attr_ptr + 8, access_right);
	write_be_u32(s, attr_ptr + 16, page_size);
	write_be_u32(s, attr_ptr + 20, 0); // pad
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_memory_null_noop(ppu::PpuState& s)
{
	// RPCS3 NULL_FUNC / todo shims (sys_memory_budget_set, get_user_memory_stat,
	// the colored allocate variants): ignored arguments, returns OK.
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice Z: memory mapper (RPCS3 sys_mmapper.cpp) ----
//
// The mapper doles out areas of a synthetic 2.5 GiB window
// [0x20000000, 0xC0000000) (RPCS3 `vm::any`) that CellForge has no real pages
// for, so areas and the shared-memory blocks mapped into them are pure
// bookkeeping; a mapped address cannot be dereferenced. Shared-memory objects
// are charged to a container (0x08000000 + n, RPCS3 `lv2_memory::id_base`)
// like RPCS3's on_id_create/on_id_destroy, and free_address of a still-mapped
// area fails EBUSY (RPCS3 `vm::unmap(must_be_empty=true)`).

// Resolves SYS_MEMORY_GRANULARITY_*/SYS_MEMORY_PAGE_SIZE_* flags to a size
// alignment; both flag sets share the 0xf00 mask (0x200 = 64K, 0x400 = 1M),
// and "0" means the 1 MiB default. 0 result = invalid flags (EINVAL).
static u32 mmapper_granularity_to_align(u64 flags)
{
	switch (flags & kSysMemGranularityMask)
	{
	case 0:
	case kSysMemPageSize1M:
		return 0x100000;
	case kSysMemPageSize64K:
		return 0x10000;
	default:
		return 0;
	}
}

// Shared-memory size/granularity validation. Returns the alignment on success
// with *err = CELL_OK; on failure returns 0 with *err set (EALIGN / EINVAL).
static u32 mmapper_shm_align(u64 size, u64 flags, u32& err)
{
	const u32 align = mmapper_granularity_to_align(flags);
	if (align == 0)
	{
		err = kCellEinval;
		return 0;
	}
	if (size % align != 0)
	{
		err = kCellEalign;
		return 0;
	}
	err = kCellOk;
	return align;
}

// Validates a raw-entry array for the `_ext` shared-memory variants (RPCS3
// mmapper_unk_entry_struct0: four u32s then a u64 type at 0x10, so 0x18/entry).
// Returns CELL_OK, or the Cell error (CELL_EFault / CELL_EINVAL / CELL_EPERM).
// Type 5 requires a debug-or-root process, which the reference model never is,
// so a type-5 entry is always CELL_EPERM (RPCS3 filters it the same way).
static u32 mmapper_entries_check(ppu::PpuState& s, u32 entries, s32 count)
{
	if (count <= 0 || count > 0x10)
	{
		return kCellEinval;
	}
	if (entries == 0 || !s.mem.valid(entries, static_cast<u32>(count) * 0x18u))
	{
		return kCellEfault;
	}
	bool perm = false;
	for (s32 i = 0; i < count; i++)
	{
		const u64 type = read_be_u64(s, entries + static_cast<u32>(i) * 0x18u + 0x10u);
		switch (type)
		{
		case 0:
		case 1:
		case 3:
			break;
		case 5:
			perm = true;
			break;
		default:
			return kCellEperm;
		}
	}
	return perm ? kCellEperm : kCellOk;
}

// Finds the lowest guest address in the mapper window that can host a
// contiguous `size`-byte area aligned to `alignment` without overlapping a
// live area; 0 when the window is exhausted (RPCS3 vm::find_map first-fit).
static u32 mmapper_find_free_area(const std::vector<KernelMmapArea>& areas,
                                  u64 size, u32 alignment)
{
	u64 base = kMmapperAnyStart;
	while (base < kMmapperAnyEnd)
	{
		const u64 aligned = (base + alignment - 1u) & ~(static_cast<u64>(alignment) - 1u);
		if (aligned + size > kMmapperAnyEnd)
		{
			return 0;
		}
		bool overlaps = false;
		for (const KernelMmapArea& a : areas)
		{
			if (!a.alive)
			{
				continue;
			}
			if (aligned < static_cast<u64>(a.addr) + a.size &&
			    aligned + size > static_cast<u64>(a.addr))
			{
				base = static_cast<u64>(a.addr) + a.size; // jump past the collision
				overlaps = true;
				break;
			}
		}
		if (!overlaps)
		{
			return static_cast<u32>(aligned);
		}
	}
	return 0;
}

DispatchResult PpuKernel::handle_mmapper_allocate_address(ppu::PpuState& s)
{
	// sys_mmapper_allocate_address(u64 size, u64 flags, u64 alignment,
	//                              vm::ptr<u32> alloc_addr): reserves an
	// alignment-aligned range of the mapper window. Size must be a 32 MiB
	// multiple, alignment must be 0x10000000..0x80000000 (0 = psl1ght default,
	// RPCS3 line 148 workaround). Out-param, then first-fit placement, then
	// the area (RPCS3 allocates the area before writing the out-param, but a
	// bad pointer just faults: EFault preferred for the reference model).
	const u64 size = s.gpr[3];
	const u64 flags = s.gpr[4];
	u64 alignment = s.gpr[5];
	const u32 addr_ptr = static_cast<u32>(s.gpr[6]);

	if (size == 0 || size % 0x10000000u != 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (size > 0xffffffffull)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	if (alignment == 0)
	{
		alignment = 0x10000000u;
	}
	if (alignment != 0x10000000u && alignment != 0x20000000u &&
	    alignment != 0x40000000u && alignment != 0x80000000u)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	const u32 page_flags = static_cast<u32>(flags & kSysMemPageSizeMask);
	if (addr_ptr == 0 || !s.mem.valid(addr_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 addr = mmapper_find_free_area(mmap_areas_, size, static_cast<u32>(alignment));
	if (addr == 0)
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	write_be_u32(s, addr_ptr, addr);
	mmap_areas_.push_back(KernelMmapArea{addr, static_cast<u32>(size), page_flags, true, {}});
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_allocate_fixed_address(ppu::PpuState& s)
{
	// sys_mmapper_allocate_fixed_address(): maps the fixed 256 MiB window
	// [0xB0000000, 0xC0000000) once; overlapping an existing area is EEXIST
	// (RPCS3 vm::map returns false).
	for (const KernelMmapArea& a : mmap_areas_)
	{
		if (a.alive && a.addr < kMmapperFixedAddr + kMmapperFixedSize &&
		    static_cast<u64>(a.addr) + a.size > kMmapperFixedAddr)
		{
			s.gpr[3] = kCellEexist;
			return DispatchResult::Continue;
		}
	}
	mmap_areas_.push_back(KernelMmapArea{kMmapperFixedAddr, kMmapperFixedSize,
	                                     static_cast<u32>(kSysMemPageSize1M), true, {}});
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

namespace mmapper_detail
{
// Index of the block mapped exactly at `addr` in area `a`, or -1.
inline s32 block_at(const KernelMmapArea& a, u32 addr)
{
	for (std::size_t i = 0; i < a.blocks.size(); i++)
	{
		if (a.blocks[i].at == addr)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}
} // namespace mmapper_detail

DispatchResult PpuKernel::handle_mmapper_free_address(ppu::PpuState& s)
{
	// sys_mmapper_free_address(u32 addr): releases an area by base address.
	// EINVAL outside the window or for a non-base address; EBUSY while the
	// area still holds mapped shared memory (RPCS3 vm::unmap must_be_empty);
	// a page-fault notification on the area is disconnected here (RPCS3 line
	// 552-570).
	const u32 addr = static_cast<u32>(s.gpr[3]);
	const s32 ai = find_mmap_area(addr);
	if (ai < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	KernelMmapArea& area = mmap_areas_[static_cast<std::size_t>(ai)];
	if (!area.blocks.empty())
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	for (std::size_t i = 0; i < mmap_pf_.size(); i++)
	{
		if (mmap_pf_[i].start_addr == addr)
		{
			const u32 port_id = mmap_pf_[i].port_id;
			mmap_pf_.erase(mmap_pf_.begin() + static_cast<std::ptrdiff_t>(i));
			for (KernelEventPort& p : event_ports_)
			{
				if (p.alive && p.id == port_id)
				{
					p.queue_id = 0; // disconnect, then destroy
					p.alive = false;
				}
			}
			break;
		}
	}
	area.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_allocate_shared_memory(ppu::PpuState& s)
{
	// sys_mmapper_allocate_shared_memory(u64 ipc_key, u64 size, u64 flags,
	//                                    vm::ptr<u32> mem_id): creates shared
	// memory charged to the default container. ipc_key == SYS_MMAPPER_NO_SHM_KEY
	// means not process-shared (key cleared). A dedicated ipc_key is never
	// deduplicated across calls (single-process divergence from RPCS3 idm).
	const u64 ipc_key = s.gpr[3];
	const u64 size = s.gpr[4];
	const u64 flags = s.gpr[5];
	const u32 mem_ptr = static_cast<u32>(s.gpr[6]);

	if (size == 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (mem_ptr == 0 || !s.mem.valid(mem_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u32 err = kCellOk;
	const u32 align = mmapper_shm_align(size, flags, err);
	if (err != kCellOk)
	{
		s.gpr[3] = err;
		return DispatchResult::Continue;
	}
	if (!mmap_shm_charge(0, size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	const bool pshared = ipc_key != kMmapperNoShmKey;
	KernelMmapShm m;
	m.alive = true;
	m.id = next_mmap_shm_id_++;
	m.size = static_cast<u32>(size);
	m.align = align;
	m.flags = flags;
	m.key = pshared ? ipc_key : 0;
	m.pshared = pshared;
	m.ct = 0;
	write_be_u32(s, mem_ptr, m.id);
	mmap_shms_.push_back(m);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_allocate_shared_memory_from_container(ppu::PpuState& s)
{
	// sys_mmapper_allocate_shared_memory_from_container(u64 ipc_key, u64 size,
	//     u32 cid, u64 flags, vm::ptr<u32> mem_id): charged to a named
	// container; unknown cid is ESRCH (RPCS3 lv2_memory_container look-up).
	const u64 ipc_key = s.gpr[3];
	const u64 size = s.gpr[4];
	const u32 cid = static_cast<u32>(s.gpr[5]);
	const u64 flags = s.gpr[6];
	const u32 mem_ptr = static_cast<u32>(s.gpr[7]);

	if (size == 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (mem_ptr == 0 || !s.mem.valid(mem_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	u32 err = kCellOk;
	const u32 align = mmapper_shm_align(size, flags, err);
	if (err != kCellOk)
	{
		s.gpr[3] = err;
		return DispatchResult::Continue;
	}
	bool found = false;
	for (const KernelMemContainer& c : mem_containers_)
	{
		if (c.id == cid)
		{
			found = true;
			break;
		}
	}
	if (!found)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (!mmap_shm_charge(cid, size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	const bool pshared = ipc_key != kMmapperNoShmKey;
	KernelMmapShm m;
	m.alive = true;
	m.id = next_mmap_shm_id_++;
	m.size = static_cast<u32>(size);
	m.align = align;
	m.flags = flags;
	m.key = pshared ? ipc_key : 0;
	m.pshared = pshared;
	m.ct = cid;
	write_be_u32(s, mem_ptr, m.id);
	mmap_shms_.push_back(m);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_allocate_shared_memory_ext(ppu::PpuState& s)
{
	// sys_mmapper_allocate_shared_memory_ext(u64 ipc_key, u64 size, u32 flags,
	//     vm::ptr<mmapper_unk_entry_struct0> entries, s32 entry_count,
	//     vm::ptr<u32> mem_id): always process-shared; flag bits outside the
	//     granularity mask are EINVAL.
	const u64 ipc_key = s.gpr[3];
	const u64 size = s.gpr[4];
	const u64 flags = s.gpr[5];
	const u32 entries = static_cast<u32>(s.gpr[6]);
	const s32 count = static_cast<s32>(s.gpr[7]);
	const u32 mem_ptr = static_cast<u32>(s.gpr[8]);

	if (size == 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (flags & ~kSysMemGranularityMask)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (mem_ptr == 0 || !s.mem.valid(mem_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 entry_err = mmapper_entries_check(s, entries, count);
	if (entry_err != kCellOk)
	{
		s.gpr[3] = entry_err;
		return DispatchResult::Continue;
	}
	u32 err = kCellOk;
	const u32 align = mmapper_shm_align(size, flags, err);
	if (err != kCellOk)
	{
		s.gpr[3] = err;
		return DispatchResult::Continue;
	}
	if (!mmap_shm_charge(0, size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	KernelMmapShm m;
	m.alive = true;
	m.id = next_mmap_shm_id_++;
	m.size = static_cast<u32>(size);
	m.align = align;
	m.flags = flags;
	m.key = ipc_key;
	m.pshared = true;
	m.ct = 0;
	write_be_u32(s, mem_ptr, m.id);
	mmap_shms_.push_back(m);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_allocate_shared_memory_from_container_ext(ppu::PpuState& s)
{
	// sys_mmapper_allocate_shared_memory_from_container_ext(u64 ipc_key,
	//     u64 size, u64 flags, u32 cid,
	//     vm::ptr<mmapper_unk_entry_struct0> entries, s32 entry_count,
	//     vm::ptr<u32> mem_id): like the non-ext from_container variant but
	//     always process-shared, with entry validation. Uses the page-size
	//     flag mask (RPCS3 line 409-439).
	const u64 ipc_key = s.gpr[3];
	const u64 size = s.gpr[4];
	const u64 flags = s.gpr[5];
	const u32 cid = static_cast<u32>(s.gpr[6]);
	const u32 entries = static_cast<u32>(s.gpr[7]);
	const s32 count = static_cast<s32>(s.gpr[8]);
	const u32 mem_ptr = static_cast<u32>(s.gpr[9]);

	if (size == 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (flags & ~kSysMemPageSizeMask)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (mem_ptr == 0 || !s.mem.valid(mem_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 entry_err = mmapper_entries_check(s, entries, count);
	if (entry_err != kCellOk)
	{
		s.gpr[3] = entry_err;
		return DispatchResult::Continue;
	}
	u32 err = kCellOk;
	const u32 align = mmapper_shm_align(size, flags, err);
	if (err != kCellOk)
	{
		s.gpr[3] = err;
		return DispatchResult::Continue;
	}
	bool found = false;
	for (const KernelMemContainer& c : mem_containers_)
	{
		if (c.id == cid)
		{
			found = true;
			break;
		}
	}
	if (!found)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (!mmap_shm_charge(cid, size))
	{
		s.gpr[3] = kCellEnomem;
		return DispatchResult::Continue;
	}
	KernelMmapShm m;
	m.alive = true;
	m.id = next_mmap_shm_id_++;
	m.size = static_cast<u32>(size);
	m.align = align;
	m.flags = flags;
	m.key = ipc_key;
	m.pshared = true;
	m.ct = cid;
	write_be_u32(s, mem_ptr, m.id);
	mmap_shms_.push_back(m);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_free_shared_memory(ppu::PpuState& s)
{
	// sys_mmapper_free_shared_memory(u32 mem_id): refunds the object's bytes to
	// its container, EBUSY while any mapping exists, ESRCH for a bad id.
	const u32 mem_id = static_cast<u32>(s.gpr[3]);
	const s32 mi = find_mmap_shm(mem_id);
	if (mi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelMmapShm& m = mmap_shms_[static_cast<std::size_t>(mi)];
	if (m.counter != 0)
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	mmap_shm_refund(m.ct, m.size);
	m.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_map_shared_memory(ppu::PpuState& s)
{
	// sys_mmapper_map_shared_memory(u32 addr, u32 mem_id, u64 flags): maps a
	// shared-memory object at a fixed address inside any area (flags unused).
	// The object's alignment must cover the area's page size and the address
	// must be page-aligned; falloc is EBUSY on overlap or out-of-bounds.
	const u32 addr = static_cast<u32>(s.gpr[3]);
	const u32 mem_id = static_cast<u32>(s.gpr[4]);
	const s32 ai = find_mmap_area_cover(addr);
	if (ai < 0 || addr < kMmapperAnyStart || addr >= kMmapperAnyEnd)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 mi = find_mmap_shm(mem_id);
	if (mi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelMmapArea& area = mmap_areas_[static_cast<std::size_t>(ai)];
	KernelMmapShm& m = mmap_shms_[static_cast<std::size_t>(mi)];
	const u32 page_alignment = area.page_flags == kSysMemPageSize64K ? 0x10000u : 0x100000u;
	if (m.align < page_alignment)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (addr % page_alignment != 0)
	{
		s.gpr[3] = kCellEalign;
		return DispatchResult::Continue;
	}
	if (static_cast<u64>(addr) + m.size > static_cast<u64>(area.addr) + area.size ||
	    mmapper_detail::block_at(area, addr) >= 0)
	{
		s.gpr[3] = kCellEbusy;
		return DispatchResult::Continue;
	}
	area.blocks.push_back(KernelMmapBlock{addr, m.size, m.id});
	m.counter++;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_unmap_shared_memory(ppu::PpuState& s)
{
	// sys_mmapper_unmap_shared_memory(u32 addr, vm::ptr<u32> mem_id): removes
	// the mapping at `addr` and returns the shared-memory id it referenced.
	const u32 addr = static_cast<u32>(s.gpr[3]);
	const u32 mem_ptr = static_cast<u32>(s.gpr[4]);
	const s32 ai = find_mmap_area_cover(addr);
	if (ai < 0 || addr < kMmapperAnyStart || addr >= kMmapperAnyEnd)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	KernelMmapArea& area = mmap_areas_[static_cast<std::size_t>(ai)];
	const s32 bi = mmapper_detail::block_at(area, addr);
	if (bi < 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (mem_ptr == 0 || !s.mem.valid(mem_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 id = area.blocks[static_cast<std::size_t>(bi)].shm;
	area.blocks.erase(area.blocks.begin() + static_cast<std::ptrdiff_t>(bi));
	const s32 mi = find_mmap_shm(id);
	if (mi >= 0)
	{
		mmap_shms_[static_cast<std::size_t>(mi)].counter--;
	}
	write_be_u32(s, mem_ptr, id);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_search_and_map(ppu::PpuState& s)
{
	// sys_mmapper_search_and_map(u32 start_addr, u32 mem_id, u64 flags,
	//     vm::ptr<u32> alloc_addr): start_addr must be an area base; maps the
	//     object into the first free slot aligned to its own alignment.
	const u32 start_addr = static_cast<u32>(s.gpr[3]);
	const u32 mem_id = static_cast<u32>(s.gpr[4]);
	const u32 addr_ptr = static_cast<u32>(s.gpr[6]);
	const s32 ai = find_mmap_area(start_addr);
	if (ai < 0 || start_addr < kMmapperAnyStart || start_addr >= kMmapperAnyEnd)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 mi = find_mmap_shm(mem_id);
	if (mi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelMmapArea& area = mmap_areas_[static_cast<std::size_t>(ai)];
	KernelMmapShm& m = mmap_shms_[static_cast<std::size_t>(mi)];
	const u32 page_alignment = area.page_flags == kSysMemPageSize64K ? 0x10000u : 0x100000u;
	if (m.align < page_alignment)
	{
		s.gpr[3] = kCellEalign; // RPCS3 returns EALIGN here (EINVAL for map, line 707)
		return DispatchResult::Continue;
	}
	if (addr_ptr == 0 || !s.mem.valid(addr_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	// First slot at/after the area base aligned to the object, overlapping no
	// existing block (RPCS3 area->alloc first-fit).
	u64 cand = (static_cast<u64>(area.addr) + m.align - 1u) &
	           ~(static_cast<u64>(m.align) - 1u);
	while (cand + m.size <= static_cast<u64>(area.addr) + area.size)
	{
		bool overlaps = false;
		for (const KernelMmapBlock& b : area.blocks)
		{
			if (cand < static_cast<u64>(b.at) + b.size && cand + m.size > b.at)
			{
				overlaps = true;
				cand = static_cast<u64>(b.at) + b.size;
				cand = (cand + m.align - 1u) & ~(static_cast<u64>(m.align) - 1u);
				break;
			}
		}
		if (!overlaps)
		{
			area.blocks.push_back(KernelMmapBlock{static_cast<u32>(cand), m.size, m.id});
			m.counter++;
			write_be_u32(s, addr_ptr, static_cast<u32>(cand));
			s.gpr[3] = kCellOk;
			return DispatchResult::Continue;
		}
	}
	s.gpr[3] = kCellEnomem;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_set_shared_memory_flag(ppu::PpuState& s)
{
	s.gpr[3] = kCellOk; // RPCS3 null_func
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_get_shared_memory_attribute(ppu::PpuState& s)
{
	s.gpr[3] = kCellOk; // RPCS3 null_func
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_change_address_access_right(ppu::PpuState& s)
{
	s.gpr[3] = kCellOk; // RPCS3 sys_mapper.cpp line 500-507
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_mmapper_enable_page_fault_notification(ppu::PpuState& s)
{
	// sys_mmapper_enable_page_fault_notification(u32 start_addr, u32
	//     event_queue_id): wires a dedicated local event port (key
	//     SYS_MEMORY_PAGE_FAULT_EVENT_KEY) for the area base to the queue.
	//     Duplicate registrations are EBUSY (the freshly created port is torn
	//     down, mirroring RPCS3), and free_address releases the entry/port.
	const u32 start_addr = static_cast<u32>(s.gpr[3]);
	const u32 queue_id = static_cast<u32>(s.gpr[4]);
	const s32 ai = find_mmap_area(start_addr);
	if (ai < 0 || start_addr < kMmapperAnyStart || start_addr >= kMmapperAnyEnd)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const s32 qi = find_event_queue(queue_id);
	if (qi < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelEventPort p;
	p.alive = true;
	p.id = next_sync_id_++;
	p.type = kEventPortLocal;
	p.name = kPageFaultEventKey;
	p.queue_id = event_queues_[static_cast<std::size_t>(qi)].id;
	for (const KernelMmapPf& e : mmap_pf_)
	{
		if (e.start_addr == start_addr)
		{
			p.alive = false; // duplicate: RPCS3 disconnects + destroys the port
			s.gpr[3] = kCellEbusy;
			return DispatchResult::Continue;
		}
	}
	const u32 port_id = p.id;
	mmap_pf_.push_back(KernelMmapPf{start_addr, queue_id, port_id});
	event_ports_.push_back(std::move(p));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice N: in-memory file subsystem (RPCS3 sys_fs.cpp) ----

// Reads a NUL-terminated guest string into `out`, bounded by kFsPathMax.
// Returns false for an unreadable range, an empty path, or no terminator.
static bool read_guest_cstr(ppu::PpuState& s, u32 addr, std::string& out, bool allow_empty)
{
	out.clear();
	if (addr == 0)
	{
		return false;
	}
	for (u32 i = 0; i < kFsPathMax; i++)
	{
		if (!s.mem.valid(addr + i, 1))
		{
			return false;
		}
		const char c = static_cast<char>(*s.mem.cptr(addr + i));
		if (c == '\0')
		{
			return allow_empty || !out.empty();
		}
		out.push_back(c);
	}
	return false; // unterminated within the cap
}

// Reads a NUL-terminated guest string capped at `kSysPrxModuleNameSize` bytes,
// mirroring RPCS3's `vm::read_string(name.addr(), 28, ...)` for module-name
// lookups: unreadable memory fails, an empty string is allowed, and an
// unterminated buffer yields exactly the cap bytes.
static bool read_guest_name(ppu::PpuState& s, u32 addr, std::string& out)
{
	out.clear();
	if (addr == 0)
	{
		return false;
	}
	for (u32 i = 0; i < kSysPrxModuleNameSize; i++)
	{
		if (!s.mem.valid(addr + i, 1))
		{
			return false;
		}
		const char c = static_cast<char>(*s.mem.cptr(addr + i));
		if (c == '\0')
		{
			return true;
		}
		out.push_back(c);
	}
	return true;
}

// Returns the parent directory of a normalized path: "" for a top-level name
// and "/" for a direct child of root (slice Q).
static std::string fs_parent_path(std::string_view path)
{
	const std::size_t slash = path.rfind('/');
	if (slash == std::string_view::npos)
	{
		return "";
	}
	if (slash == 0)
	{
		return "/";
	}
	return std::string(path.substr(0, slash));
}

s32 PpuKernel::find_fs_file(std::string_view path) const
{
	for (std::size_t i = 0; i < fs_files_.size(); i++)
	{
		if (fs_files_[i].alive && fs_files_[i].path == path)
		{
			return static_cast<s32>(i);
		}
	}
	for (std::size_t i = 0; i < fs_files_.size(); i++)
	{
		if (fs_files_[i].alive && path_equal_ci(fs_files_[i].path, path))
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_fs_fd(u32 id) const
{
	for (std::size_t i = 0; i < fs_fds_.size(); i++)
	{
		if (fs_fds_[i].open && fs_fds_[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

s32 PpuKernel::find_fs_dir_entry(std::string_view path) const
{
	for (std::size_t i = 0; i < fs_dir_paths_.size(); i++)
	{
		if (fs_dir_paths_[i] == path)
		{
			return static_cast<s32>(i);
		}
	}
	for (std::size_t i = 0; i < fs_dir_paths_.size(); i++)
	{
		if (path_equal_ci(fs_dir_paths_[i], path))
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

bool PpuKernel::fs_is_dir(std::string_view path) const
{
	if (path == "/")
	{
		return true;
	}
	if (find_fs_dir_entry(path) >= 0)
	{
		return true;
	}
	std::string prefix(path);
	prefix.push_back('/');
	for (const KernelFsFile& f : fs_files_)
	{
		if (f.alive && path_starts_with_ci(f.path, prefix))
		{
			return true;
		}
	}
	return false;
}

bool PpuKernel::fs_dir_has_children(std::string_view path) const
{
	if (path == "/")
	{
		return !fs_files_.empty() || !fs_dir_paths_.empty();
	}
	std::string prefix(path);
	prefix.push_back('/');
	for (const KernelFsFile& f : fs_files_)
	{
		if (f.alive && path_starts_with_ci(f.path, prefix))
		{
			return true;
		}
	}
	for (const std::string& d : fs_dir_paths_)
	{
		if (d != path && path_starts_with_ci(d, prefix))
		{
			return true;
		}
	}
	return false;
}

u64 PpuKernel::fs_file_size(const KernelFsFile& file)
{
	return file.loaded ? static_cast<u64>(file.data.size()) : file.size;
}

bool PpuKernel::materialize_fs_file(std::size_t index)
{
	KernelFsFile& file = fs_files_[index];
	if (file.loaded)
	{
		return true;
	}
	if (!storage_seed_.read_file)
	{
		return false;
	}
	std::vector<u8> data;
	std::string error;
	const std::string_view source = file.source_path.empty() ? file.path : file.source_path;
	if (!storage_seed_.read_file(source, data, error))
	{
		return false;
	}
	file.data = std::move(data);
	file.size = file.data.size();
	file.loaded = true;
	return true;
}

void PpuKernel::load_storage_seed()
{
	auto add_dir = [this](const std::string& path) {
		if (path.empty() || path == "/")
		{
			return;
		}
		for (std::size_t slash = path.find('/', 1); slash != std::string::npos;
		     slash = path.find('/', slash + 1))
		{
			if (find_fs_dir_entry(std::string_view(path).substr(0, slash)) < 0)
			{
				fs_dir_paths_.push_back(path.substr(0, slash));
			}
		}
		if (find_fs_dir_entry(path) < 0)
		{
			fs_dir_paths_.push_back(path);
		}
	};

	for (const StorageSeedEntry& entry : storage_seed_.entries)
	{
		std::string path;
		std::string error;
		if (!VirtualStorage::canonicalize(entry.path, path, error) || path.empty() ||
		    path == "/")
		{
			continue;
		}
		if (entry.directory)
		{
			add_dir(path);
			continue;
		}
		const std::size_t slash = path.rfind('/');
		if (slash != std::string::npos && slash != 0)
		{
			add_dir(path.substr(0, slash));
		}
		if (find_fs_file(path) >= 0)
		{
			continue;
		}
		fs_files_.push_back(KernelFsFile{path, {}, entry.source_path.empty() ? path : entry.source_path,
		                                 entry.size, false, true});
	}
	for (const StorageSeedFile& file : storage_seed_.files)
	{
		std::string path;
		std::string error;
		if (!VirtualStorage::canonicalize(file.path, path, error) || path.empty())
		{
			continue;
		}
		const s32 index = find_fs_file(path);
		if (index < 0)
		{
			fs_files_.push_back(KernelFsFile{path, file.data, path, file.data.size(), true, true});
		}
		else
		{
			KernelFsFile& existing = fs_files_[static_cast<std::size_t>(index)];
			existing.data = file.data;
			existing.source_path = path;
			existing.size = file.data.size();
			existing.loaded = true;
			existing.alive = true;
		}
	}
}

void PpuKernel::reset_fs()
{
	fs_files_.clear();
	fs_dir_paths_.clear();
	fs_dirs_.clear();
	fs_fds_.clear();
	next_fd_ = 1;
	load_storage_seed();
}

bool PpuKernel::mount_storage(std::string guest_root, std::string source_root, bool read_only)
{
	return storage_.mount(std::move(guest_root), std::move(source_root), read_only);
}

void PpuKernel::reset_storage_mounts()
{
	storage_.clear();
	storage_.mount("/dev_hdd0", "/dev_hdd0", false);
	storage_.mount("/dev_bdvd", "/dev_bdvd", true);
}

bool PpuKernel::configure_title_storage(std::string title_id, std::string app_home_source,
                                        std::string disc_root)
{
	if (title_id.empty() || title_id.find('/') != std::string::npos ||
	    title_id.find('\\') != std::string::npos || title_id == "." || title_id == ".." ||
	    title_id.find(':') != std::string::npos)
	{
		return false;
	}
	if (app_home_source.empty())
	{
		app_home_source = "/dev_hdd0/game/" + title_id + "/USRDIR";
	}
	if (disc_root.empty())
	{
		disc_root = "/dev_bdvd/PS3_GAME";
	}
	if (!mount_storage("/app_home", app_home_source, false))
	{
		return false;
	}
	const std::string save_root =
	    "/dev_hdd0/home/00000001/savedata/" + title_id;
	if (!seed_storage_directory(app_home_source) || !seed_storage_directory(disc_root) ||
	    !seed_storage_directory(save_root))
	{
		return false;
	}
	title_id_ = std::move(title_id);
	return true;
}

void PpuKernel::set_storage_seed(StorageSeed seed)
{
	storage_seed_ = std::move(seed);
	reset_fs();
}

bool PpuKernel::seed_storage_file(std::string path, std::vector<u8> data)
{
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid || resolved.path.empty() || resolved.path == "/")
	{
		return false;
	}
	path = resolved.path;
	const std::size_t slash = path.rfind('/');
	if (slash != std::string::npos && slash != 0)
	{
		seed_storage_directory(path.substr(0, slash));
	}
	const s32 index = find_fs_file(path);
	if (index < 0)
	{
		fs_files_.push_back(KernelFsFile{path, data, path, data.size(), true, true});
	}
	else
	{
		KernelFsFile& existing = fs_files_[static_cast<std::size_t>(index)];
		existing.data = data;
		existing.source_path = path;
		existing.size = data.size();
		existing.loaded = true;
		existing.alive = true;
	}

	bool stored = false;
	for (StorageSeedFile& file : storage_seed_.files)
	{
		if (file.path == path)
		{
			file.data = std::move(data);
			stored = true;
			break;
		}
	}
	if (!stored)
	{
		storage_seed_.files.push_back(StorageSeedFile{path, std::move(data)});
	}
	return true;
}

bool PpuKernel::seed_storage_directory(std::string path)
{
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		return false;
	}
	path = resolved.path;
	if (path.empty())
	{
		return true;
	}
	if (path == "/")
	{
		return true;
	}

	std::vector<std::string> directories;
	for (std::size_t slash = path.find('/', 1); slash != std::string::npos;
	     slash = path.find('/', slash + 1))
	{
		directories.push_back(path.substr(0, slash));
	}
	directories.push_back(path);
	for (const std::string& directory : directories)
	{
		if (find_fs_dir_entry(directory) < 0)
		{
			fs_dir_paths_.push_back(directory);
		}
		bool in_seed = false;
		for (const StorageSeedEntry& entry : storage_seed_.entries)
		{
			if (entry.path == directory)
			{
				in_seed = true;
				break;
			}
		}
		if (!in_seed)
		{
			storage_seed_.entries.push_back(StorageSeedEntry{directory, {}, 0, true});
		}
	}
	return true;
}

StorageSeed PpuKernel::storage_snapshot()
{
	StorageSeed snapshot;
	snapshot.read_file = storage_seed_.read_file;
	for (const std::string& directory : fs_dir_paths_)
	{
		snapshot.entries.push_back(StorageSeedEntry{directory, {}, 0, true});
	}
	for (const KernelFsFile& file : fs_files_)
	{
		if (!file.alive)
		{
			continue;
		}
		snapshot.entries.push_back(StorageSeedEntry{
			file.path, file.source_path.empty() ? file.path : file.source_path, fs_file_size(file),
			false});
		if (file.loaded)
		{
			snapshot.files.push_back(StorageSeedFile{file.path, file.data});
		}
	}
	return snapshot;
}

bool PpuKernel::valid_save_data_name(std::string_view name, bool directory)
{
	const std::size_t max = directory ? kCellSaveDataDirNameMax : kCellSaveDataFileNameMax;
	if (name.empty() || name.size() >= max || name == "." || name == "..")
	{
		return false;
	}
	if (directory)
	{
		if (name.front() == '_')
		{
			return false;
		}
		for (char c : name)
		{
			if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
			{
				continue;
			}
			return false;
		}
		return true;
	}
	if (name.front() == '.')
	{
		return false;
	}
	for (char c : name)
	{
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
		{
			continue;
		}
		return false;
	}
	return true;
}

std::string PpuKernel::save_data_root() const
{
	if (title_id_.empty())
	{
		return {};
	}
	return "/dev_hdd0/home/00000001/savedata/" + title_id_;
}

bool PpuKernel::save_data_subpath(std::string_view dir_name, std::string_view file_name,
                                  std::string& out) const
{
	if (!valid_save_data_name(dir_name, true))
	{
		return false;
	}
	const std::string root = save_data_root();
	if (root.empty())
	{
		return false;
	}
	std::string guest = root + "/" + std::string(dir_name);
	if (!file_name.empty())
	{
		if (!valid_save_data_name(file_name, false))
		{
			return false;
		}
		guest += "/" + std::string(file_name);
	}
	const ResolvedStoragePath root_resolved = storage_.resolve(root);
	const ResolvedStoragePath resolved = storage_.resolve(guest);
	if (!root_resolved.valid || root_resolved.read_only || !resolved.valid ||
	    resolved.read_only)
	{
		return false;
	}
	if (resolved.path == root_resolved.path)
	{
		if (!file_name.empty())
		{
			return false;
		}
	}
	else if (resolved.path.rfind(root_resolved.path + "/", 0) != 0)
	{
		return false;
	}
	out = resolved.path;
	return true;
}

bool PpuKernel::save_data_directory_exists(std::string_view dir_name) const
{
	std::string path;
	return save_data_subpath(dir_name, {}, path) && fs_is_dir(path);
}

bool PpuKernel::save_data_write_file(std::string_view dir_name, std::string_view file_name,
                                     std::vector<u8> data)
{
	std::string path;
	if (!save_data_subpath(dir_name, file_name, path))
	{
		return false;
	}
	return seed_storage_file(std::move(path), std::move(data));
}

bool PpuKernel::save_data_read_file(std::string_view dir_name, std::string_view file_name,
                                    std::vector<u8>& out)
{
	std::string path;
	if (!save_data_subpath(dir_name, file_name, path))
	{
		return false;
	}
	const s32 index = find_fs_file(path);
	if (index < 0 || !materialize_fs_file(static_cast<std::size_t>(index)))
	{
		return false;
	}
	out = fs_files_[static_cast<std::size_t>(index)].data;
	return true;
}

bool PpuKernel::save_data_delete(std::string_view dir_name)
{
	std::string path;
	if (!save_data_subpath(dir_name, {}, path) || !fs_is_dir(path))
	{
		return false;
	}
	const std::string prefix = path + "/";
	auto under = [&](const std::string& candidate) {
		return candidate == path || candidate.rfind(prefix, 0) == 0;
	};
	for (KernelFsFile& file : fs_files_)
	{
		if (file.alive && under(file.path))
		{
			file.alive = false;
		}
	}
	fs_dir_paths_.erase(std::remove_if(fs_dir_paths_.begin(), fs_dir_paths_.end(), under),
	                    fs_dir_paths_.end());
	storage_seed_.entries.erase(
	    std::remove_if(storage_seed_.entries.begin(), storage_seed_.entries.end(),
	                   [&](const StorageSeedEntry& entry) { return under(entry.path); }),
	    storage_seed_.entries.end());
	storage_seed_.files.erase(
	    std::remove_if(storage_seed_.files.begin(), storage_seed_.files.end(),
	                   [&](const StorageSeedFile& file) { return under(file.path); }),
	    storage_seed_.files.end());
	return true;
}

std::vector<std::string> PpuKernel::save_data_directories() const
{
	std::vector<std::string> out;
	const std::string root = save_data_root();
	if (root.empty())
	{
		return out;
	}
	const ResolvedStoragePath root_resolved = storage_.resolve(root);
	if (!root_resolved.valid)
	{
		return out;
	}
	const std::string prefix = root_resolved.path + "/";
	for (const std::string& path : fs_dir_paths_)
	{
		if (path.rfind(prefix, 0) != 0)
		{
			continue;
		}
		const std::string name = path.substr(prefix.size());
		if (!name.empty() && name.find('/') == std::string::npos)
		{
			out.push_back(name);
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

u32 PpuKernel::save_data_size_kb(std::string_view dir_name)
{
	std::string path;
	if (!save_data_subpath(dir_name, {}, path) || !fs_is_dir(path))
	{
		return 0;
	}
	const std::string prefix = path + "/";
	u64 total = 0;
	for (const KernelFsFile& file : fs_files_)
	{
		if (file.alive && file.path.rfind(prefix, 0) == 0)
		{
			total += fs_file_size(file);
		}
	}
	return static_cast<u32>((total + 1023) / 1024);
}

DispatchResult PpuKernel::handle_fs_open(ppu::PpuState& s)
{
	// sys_fs_open(path, flags, fd*, mode, arg, size): the in-memory model maps
	// the guest path directly. `mode`/`arg`/`size` are only meaningful for
	// sdata/edata files, which are out of scope here.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const s32 requested_flags = static_cast<s32>(static_cast<u32>(s.gpr[4]));
	s32 flags = requested_flags;
	const u32 fd_ptr = static_cast<u32>(s.gpr[5]);

	if (fd_ptr == 0 || !s.mem.valid(fd_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::string path;
	// An empty path names an entry in the root directory rather than being a
	// malformed string, so unlike the other guest strings it is accepted.
	if (!read_guest_cstr(s, path_ptr, path, true))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	path = resolved.path;
	if (std::getenv("CELLFORGE_TRACE_FS") != nullptr)
	{
		std::fprintf(stderr, "fs_open path=\"%s\" flags=0x%x\n", path.c_str(),
		             static_cast<u32>(flags));
	}
	// Unknown flag bits and the reserved access mode (0000003) are EINVAL.
	const s32 known = kFsOAccmode | kFsOCreat | kFsOExcl | kFsOTrunc | kFsOAppend | kFsOUnk;
	if ((flags & ~known) != 0 || (flags & kFsOAccmode) == kFsOAccmode)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (resolved.read_only)
	{
		flags &= ~(kFsOAccmode | kFsOCreat | kFsOExcl | kFsOTrunc | kFsOAppend);
		flags |= kFsORdonly;
	}

	s32 fi = find_fs_file(path);
	if (fi < 0)
	{
		if (fs_is_dir(path))
		{
			s.gpr[3] = kCellEisdir;
			return DispatchResult::Continue;
		}
		if (resolved.read_only && (requested_flags & kFsOCreat) != 0)
		{
			s.gpr[3] = kCellEperm;
			return DispatchResult::Continue;
		}
		if ((flags & kFsOCreat) == 0)
		{
			s.gpr[3] = kCellEnoent;
			return DispatchResult::Continue;
		}
		fs_files_.push_back(KernelFsFile{path, {}, path, 0, true, true});
		fi = static_cast<s32>(fs_files_.size() - 1);
	}
	else if ((flags & kFsOCreat) != 0 && (flags & kFsOExcl) != 0)
	{
		s.gpr[3] = kCellEexist;
		return DispatchResult::Continue;
	}

	if ((flags & kFsOTrunc) != 0)
	{
		KernelFsFile& file = fs_files_[static_cast<std::size_t>(fi)];
		file.data.clear();
		file.size = 0;
		file.loaded = true;
	}

	if (fs_open_fd_count() >= kFsMaxOpenFds)
	{
		s.gpr[3] = kCellEmfile;
		return DispatchResult::Continue;
	}

	const u32 id = next_fd_++;
	fs_fds_.push_back(KernelFsFd{id, static_cast<std::size_t>(fi), 0, flags, 0, false, true});
	write_be_u32(s, fd_ptr, id);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_read(ppu::PpuState& s)
{
	// sys_fs_read(fd, buf, nbytes, nread*). Mirrors RPCS3's checks: the nread
	// out-param is EFAULT if missing, a null buf writes nread=0 then EFAULT, and
	// an unknown fd or a write-only descriptor is EBADF (nread best-effort 0).
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u32 buf = static_cast<u32>(s.gpr[4]);
	const u64 nbytes = s.gpr[5];
	const u32 nread_ptr = static_cast<u32>(s.gpr[6]);

	if (nread_ptr == 0 || !s.mem.valid(nread_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (buf == 0)
	{
		write_be_u64(s, nread_ptr, 0);
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir ||
	    (nbytes != 0 && (fs_fds_[xi].flags & kFsOWronly) != 0))
	{
		write_be_u64(s, nread_ptr, 0);
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	if (nbytes == 0)
	{
		write_be_u64(s, nread_ptr, 0);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (nbytes > 0xFFFFFFFFull || !s.mem.valid(buf, static_cast<u32>(nbytes)))
	{
		write_be_u64(s, nread_ptr, 0);
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	KernelFsFd& f = fs_fds_[static_cast<std::size_t>(xi)];
	if (!materialize_fs_file(f.file))
	{
		write_be_u64(s, nread_ptr, 0);
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	const std::vector<u8>& data = fs_files_[f.file].data;
	const u64 remaining = f.pos < data.size() ? data.size() - f.pos : 0;
	const u32 n = static_cast<u32>(std::min<u64>(nbytes, remaining));
	if (n != 0)
	{
		std::memcpy(s.mem.ptr(buf), data.data() + f.pos, n);
	}
	f.pos += n;
	write_be_u64(s, nread_ptr, n);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_write(ppu::PpuState& s)
{
	// sys_fs_write(fd, buf, nbytes, nwrite*). An unknown fd or a read-only
	// descriptor is EBADF; O_APPEND seeks to the current end before writing.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u32 buf = static_cast<u32>(s.gpr[4]);
	const u64 nbytes = s.gpr[5];
	const u32 nwrite_ptr = static_cast<u32>(s.gpr[6]);

	if (nwrite_ptr == 0 || !s.mem.valid(nwrite_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (buf == 0)
	{
		write_be_u64(s, nwrite_ptr, 0);
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir ||
	    (nbytes != 0 && (fs_fds_[xi].flags & kFsOAccmode) == kFsORdonly))
	{
		write_be_u64(s, nwrite_ptr, 0);
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	if (nbytes == 0)
	{
		write_be_u64(s, nwrite_ptr, 0);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (nbytes > 0xFFFFFFFFull || !s.mem.valid(buf, static_cast<u32>(nbytes)))
	{
		write_be_u64(s, nwrite_ptr, 0);
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	KernelFsFd& f = fs_fds_[static_cast<std::size_t>(xi)];
	KernelFsFile& file = fs_files_[f.file];
	if (!materialize_fs_file(f.file))
	{
		write_be_u64(s, nwrite_ptr, 0);
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	if ((f.flags & kFsOAppend) != 0)
	{
		f.pos = file.data.size();
	}
	file.data.resize(std::max<u64>(file.data.size(), f.pos + nbytes));
	std::memcpy(file.data.data() + f.pos, s.mem.cptr(buf), static_cast<std::size_t>(nbytes));
	f.pos += nbytes;
	file.size = file.data.size();
	write_be_u64(s, nwrite_ptr, nbytes);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_close(ppu::PpuState& s)
{
	// sys_fs_close(fd): unknown/closed fd is EBADF; a directory descriptor must
	// be released with sys_fs_closedir. File content persists.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	fs_fds_[static_cast<std::size_t>(xi)].open = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice O: in-memory directory enumeration (RPCS3 sys_fs.cpp) ----

void PpuKernel::collect_fs_dir_entries(std::string_view path,
                                       std::vector<KernelFsDirEntry>& out) const
{
	out.clear();
	out.push_back(KernelFsDirEntry{".", true});
	out.push_back(KernelFsDirEntry{"..", true});

	// A bare root "/" matches all top-level components; otherwise children must
	// live directly under `path/`.
	std::string prefix;
	if (path != "/")
	{
		prefix.assign(path);
		prefix.push_back('/');
	}

	auto add = [&out](std::string_view name, bool dir) {
		if (name.empty())
		{
			return;
		}
		for (KernelFsDirEntry& e : out)
		{
			if (e.name == name)
			{
				e.directory = e.directory || dir;
				return;
			}
		}
		out.push_back(KernelFsDirEntry{std::string(name), dir});
	};

	for (const KernelFsFile& f : fs_files_)
	{
		if (!f.alive)
		{
			continue;
		}
		std::string_view rest;
		if (prefix.empty())
		{
			rest = f.path;
		}
		else if (path_starts_with_ci(f.path, prefix))
		{
			rest = std::string_view(f.path).substr(prefix.size());
		}
		else
		{
			continue;
		}
		const std::size_t slash = rest.find('/');
		const bool dir = slash != std::string_view::npos;
		add(dir ? rest.substr(0, slash) : rest, dir);
	}

	// Directories created with sys_fs_mkdir appear even while empty.
	for (const std::string& d : fs_dir_paths_)
	{
		std::string_view rest;
		if (prefix.empty())
		{
			rest = d;
		}
		else if (path_starts_with_ci(d, prefix))
		{
			rest = std::string_view(d).substr(prefix.size());
		}
		else
		{
			continue;
		}
		if (rest.empty() || rest.find('/') != std::string_view::npos)
		{
			continue; // the directory itself or a deeper descendant
		}
		add(rest, true);
	}

	std::sort(out.begin() + 2, out.end(),
	          [](const KernelFsDirEntry& a, const KernelFsDirEntry& b) {
		          return a.name < b.name;
	          });
}

DispatchResult PpuKernel::handle_fs_opendir(ppu::PpuState& s)
{
	// sys_fs_opendir(path, fd*): the flat in-memory VFS synthesizes a listing
	// for any path that is a prefix of stored files. An exact file match is
	// ENOTDIR; a path with no descendant files is ENOENT; a full fd table is
	// EMFILE.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const u32 fd_ptr = static_cast<u32>(s.gpr[4]);

	if (fd_ptr == 0 || !s.mem.valid(fd_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	path = resolved.path;
	if (find_fs_file(path) >= 0)
	{
		s.gpr[3] = kCellEnotdir;
		return DispatchResult::Continue;
	}
	if (!fs_is_dir(path))
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}

	std::vector<KernelFsDirEntry> entries;
	collect_fs_dir_entries(path, entries);
	if (fs_open_fd_count() >= kFsMaxOpenFds)
	{
		s.gpr[3] = kCellEmfile;
		return DispatchResult::Continue;
	}

	const u32 id = next_fd_++;
	fs_dirs_.push_back(KernelFsDir{path, std::move(entries), 0});
	fs_fds_.push_back(KernelFsFd{id, 0, fs_dirs_.size() - 1, kFsORdonly, 0, true, true});
	write_be_u32(s, fd_ptr, id);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_readdir(ppu::PpuState& s)
{
	// sys_fs_readdir(fd, CellFsDirent* dir, nread*): writes one entry and sets
	// nread = sizeof(CellFsDirent) = 258. At end of listing it writes an
	// all-zero entry with nread = 0 (RPCS3 zeroes only the first three fields
	// on non-hdd1 mounts; CellForge zero-fills for determinism).
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u32 dir_ptr = static_cast<u32>(s.gpr[4]);
	const u32 nread_ptr = static_cast<u32>(s.gpr[5]);

	if (dir_ptr == 0 || nread_ptr == 0 || !s.mem.valid(dir_ptr, kFsDirentSize) ||
	    !s.mem.valid(nread_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || !fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}

	KernelFsDir& d = fs_dirs_[fs_fds_[xi].dir];
	u8* out = s.mem.ptr(dir_ptr);
	std::memset(out, 0, kFsDirentSize);
	u64 nread = 0;
	if (d.cursor < d.entries.size())
	{
		const KernelFsDirEntry& e = d.entries[d.cursor++];
		out[0] = e.directory ? kFsTypeDirectory : kFsTypeRegular;
		const std::size_t n = std::min<std::size_t>(e.name.size(), kFsMaxFileName);
		out[1] = static_cast<u8>(n);
		if (n != 0)
		{
			std::memcpy(out + 2, e.name.data(), n);
		}
		nread = kFsDirentSize;
	}
	write_be_u64(s, nread_ptr, nread);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_closedir(ppu::PpuState& s)
{
	// sys_fs_closedir(fd): an unknown fd or a file descriptor is EBADF.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || !fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	fs_fds_[static_cast<std::size_t>(xi)].open = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice P: file metadata and positioning (RPCS3 sys_fs.cpp) ----

// Writes a 52-byte CellFsStat: mode/uid/gid (s32), then atime/mtime/ctime (s64,
// 4-byte aligned), size and blksize (u64).
static void write_fs_stat(ppu::PpuState& s, u32 ea, s32 mode, s32 uid, s32 gid,
                          s64 atime, s64 mtime, s64 ctime, u64 size, u64 blksize)
{
	write_be_u32(s, ea + 0, static_cast<u32>(mode));
	write_be_u32(s, ea + 4, static_cast<u32>(uid));
	write_be_u32(s, ea + 8, static_cast<u32>(gid));
	write_be_u64(s, ea + 12, static_cast<u64>(atime));
	write_be_u64(s, ea + 20, static_cast<u64>(mtime));
	write_be_u64(s, ea + 28, static_cast<u64>(ctime));
	write_be_u64(s, ea + 36, size);
	write_be_u64(s, ea + 44, blksize);
}

DispatchResult PpuKernel::handle_fs_stat(ppu::PpuState& s)
{
	// sys_fs_stat(path, CellFsStat* sb). The synthetic VFS has no timestamps:
	// files and non-root directories report atime/mtime/ctime = 0 with uid/gid
	// 0. Root mirrors RPCS3's admin mount (uid/gid/times = -1, size = 258).
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const u32 sb_ptr = static_cast<u32>(s.gpr[4]);

	if (sb_ptr == 0 || !s.mem.valid(sb_ptr, kFsStatSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/")
	{
		write_fs_stat(s, sb_ptr, kFsSIfdir | 0711, -1, -1, -1, -1, -1, 258, kFsBlockSize);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	const s32 fi = find_fs_file(path);
	if (fi >= 0)
	{
		const u64 size = fs_file_size(fs_files_[static_cast<std::size_t>(fi)]);
		write_fs_stat(s, sb_ptr, kFsSIfreg | 0666, 0, 0, 0, 0, 0, size, kFsBlockSize);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (fs_is_dir(path))
	{
		write_fs_stat(s, sb_ptr, kFsSIfdir | 0777, 0, 0, 0, 0, 0, kFsBlockSize,
		              kFsBlockSize);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEnoent;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_fstat(ppu::PpuState& s)
{
	// sys_fs_fstat(fd, CellFsStat* sb): file descriptors only.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u32 sb_ptr = static_cast<u32>(s.gpr[4]);

	if (sb_ptr == 0 || !s.mem.valid(sb_ptr, kFsStatSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	const u64 size = fs_file_size(fs_files_[fs_fds_[xi].file]);
	write_fs_stat(s, sb_ptr, kFsSIfreg | 0666, 0, 0, 0, 0, 0, size, kFsBlockSize);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_lseek(ppu::PpuState& s)
{
	// sys_fs_lseek(fd, offset, whence, u64* pos): SEEK_SET/CUR/END. A negative
	// resulting position or a whence outside 0..2 is EINVAL; seeking past EOF
	// is legal.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const s64 offset = static_cast<s64>(s.gpr[4]);
	const s32 whence = static_cast<s32>(static_cast<u32>(s.gpr[5]));
	const u32 pos_ptr = static_cast<u32>(s.gpr[6]);

	if (pos_ptr == 0 || !s.mem.valid(pos_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	if (whence < kFsSeekSet || whence > kFsSeekEnd)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	KernelFsFd& f = fs_fds_[static_cast<std::size_t>(xi)];
	const u64 base = whence == kFsSeekSet ? 0
	                 : whence == kFsSeekCur ? f.pos
	                                        : fs_file_size(fs_files_[f.file]);
	const u64 max_pos = 0x7fffffffffffffffull;
	u64 result = 0;
	if (offset < 0)
	{
		const u64 mag = static_cast<u64>(-(offset + 1)) + 1;
		if (mag > base)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		result = base - mag;
	}
	else
	{
		if (static_cast<u64>(offset) > max_pos - base)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		result = base + static_cast<u64>(offset);
	}
	f.pos = result;
	write_be_u64(s, pos_ptr, result);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_truncate(ppu::PpuState& s)
{
	// sys_fs_truncate(path, size): a directory (including root) is EISDIR, an
	// unknown path is ENOENT. Growth is zero-filled up to kFsMaxFileSize.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const u64 size = s.gpr[4];

	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (resolved.read_only)
	{
		s.gpr[3] = kCellErofs;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/")
	{
		s.gpr[3] = kCellEisdir;
		return DispatchResult::Continue;
	}
	const s32 fi = find_fs_file(path);
	if (fi >= 0)
	{
		if (size > kFsMaxFileSize)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		const std::size_t index = static_cast<std::size_t>(fi);
		if (size != 0 && !materialize_fs_file(index))
		{
			s.gpr[3] = kCellEnoent;
			return DispatchResult::Continue;
		}
		KernelFsFile& file = fs_files_[index];
		file.data.resize(static_cast<std::size_t>(size));
		file.size = file.data.size();
		file.loaded = true;
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (fs_is_dir(path))
	{
		s.gpr[3] = kCellEisdir;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellEnoent;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_ftruncate(ppu::PpuState& s)
{
	// sys_fs_ftruncate(fd, size): requires write access, so an O_RDONLY fd is
	// EBADF (as in RPCS3), as is an unknown or directory descriptor.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u64 size = s.gpr[4];

	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir ||
	    (fs_fds_[xi].flags & kFsOAccmode) == kFsORdonly)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	if (size > kFsMaxFileSize)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (size != 0 && !materialize_fs_file(fs_fds_[xi].file))
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	KernelFsFile& file = fs_files_[fs_fds_[xi].file];
	file.data.resize(static_cast<std::size_t>(size));
	file.size = file.data.size();
	file.loaded = true;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice Q: path mutations (RPCS3 sys_fs.cpp) ----

DispatchResult PpuKernel::handle_fs_link(ppu::PpuState& s)
{
	// sys_fs_link(from, to): RPCS3 leaves this a `todo` no-op that always
	// returns CELL_OK, so CellForge mirrors that (the arguments are not read).
	(void)s;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_mkdir(ppu::PpuState& s)
{
	// sys_fs_mkdir(path, mode): root and an existing name are EEXIST, a missing
	// parent is ENOENT, and a parent that is a file is ENOTDIR. `mode` only
	// feeds permission bits, which the synthetic VFS does not track.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);

	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (resolved.read_only)
	{
		s.gpr[3] = kCellErofs;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/" || find_fs_file(path) >= 0 || fs_is_dir(path))
	{
		s.gpr[3] = kCellEexist;
		return DispatchResult::Continue;
	}
	const std::string parent = fs_parent_path(path);
	if (!parent.empty() && parent != "/")
	{
		if (find_fs_file(parent) >= 0)
		{
			s.gpr[3] = kCellEnotdir;
			return DispatchResult::Continue;
		}
		if (!fs_is_dir(parent))
		{
			s.gpr[3] = kCellEnoent;
			return DispatchResult::Continue;
		}
	}
	fs_dir_paths_.push_back(path);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_rename(ppu::PpuState& s)
{
	// sys_fs_rename(from, to): root is EPERM, a missing source is ENOENT, an
	// existing destination is EEXIST, a missing destination parent is ENOENT
	// (ENOTDIR if that parent is a file), and moving a directory into its own
	// subtree is EINVAL. Files and directory subtrees rename by path prefix.
	const u32 from_ptr = static_cast<u32>(s.gpr[3]);
	const u32 to_ptr = static_cast<u32>(s.gpr[4]);

	std::string from;
	std::string to;
	if (!read_guest_cstr(s, from_ptr, from) || !read_guest_cstr(s, to_ptr, to))
	{
		const u32 bad = from.empty() ? from_ptr : to_ptr;
		s.gpr[3] = (bad == 0 || !s.mem.valid(bad, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath from_resolved = storage_.resolve(from);
	const ResolvedStoragePath to_resolved = storage_.resolve(to);
	if (!from_resolved.valid || !to_resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (from_resolved.read_only || to_resolved.read_only)
	{
		s.gpr[3] = kCellErofs;
		return DispatchResult::Continue;
	}
	from = from_resolved.path;
	to = to_resolved.path;

	if (from == "/" || to == "/")
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	const bool is_dir = fs_is_dir(from);
	if (find_fs_file(from) < 0 && !is_dir)
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	if (find_fs_file(to) >= 0 || fs_is_dir(to))
	{
		s.gpr[3] = kCellEexist;
		return DispatchResult::Continue;
	}
	const std::string parent = fs_parent_path(to);
	if (!parent.empty() && parent != "/")
	{
		if (find_fs_file(parent) >= 0)
		{
			s.gpr[3] = kCellEnotdir;
			return DispatchResult::Continue;
		}
		if (!fs_is_dir(parent))
		{
			s.gpr[3] = kCellEnoent;
			return DispatchResult::Continue;
		}
	}
	std::string from_prefix(from);
	from_prefix.push_back('/');
	if (is_dir && to.compare(0, from_prefix.size(), from_prefix) == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}

	std::string to_prefix(to);
	to_prefix.push_back('/');
	for (KernelFsFile& f : fs_files_)
	{
		if (!f.alive)
		{
			continue;
		}
		if (f.path == from)
		{
			f.path = to;
		}
		else if (f.path.compare(0, from_prefix.size(), from_prefix) == 0)
		{
			f.path = to_prefix + f.path.substr(from_prefix.size());
		}
	}
	for (std::string& d : fs_dir_paths_)
	{
		if (d == from)
		{
			d = to;
		}
		else if (d.compare(0, from_prefix.size(), from_prefix) == 0)
		{
			d = to_prefix + d.substr(from_prefix.size());
		}
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_rmdir(ppu::PpuState& s)
{
	// sys_fs_rmdir(path): root is EPERM, a file is ENOTDIR, a missing directory
	// is ENOENT, and a directory with any child is ENOTEMPTY.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);

	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (resolved.read_only)
	{
		s.gpr[3] = kCellErofs;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/")
	{
		s.gpr[3] = kCellEperm;
		return DispatchResult::Continue;
	}
	if (find_fs_file(path) >= 0)
	{
		s.gpr[3] = kCellEnotdir;
		return DispatchResult::Continue;
	}
	if (!fs_is_dir(path))
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	if (fs_dir_has_children(path))
	{
		s.gpr[3] = kCellEnotempty;
		return DispatchResult::Continue;
	}
	const s32 di = find_fs_dir_entry(path);
	if (di < 0)
	{
		s.gpr[3] = kCellEnotdir; // an empty implicit directory cannot exist
		return DispatchResult::Continue;
	}
	fs_dir_paths_.erase(fs_dir_paths_.begin() + di);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_unlink(ppu::PpuState& s)
{
	// sys_fs_unlink(path): root and directories are EISDIR, a missing name is
	// ENOENT. The file is tombstoned rather than erased so already-open
	// descriptors keep reading it while the name is free for reuse.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);

	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (resolved.read_only)
	{
		s.gpr[3] = kCellErofs;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/" || fs_is_dir(path))
	{
		s.gpr[3] = kCellEisdir;
		return DispatchResult::Continue;
	}
	const s32 fi = find_fs_file(path);
	if (fi < 0)
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	fs_files_[static_cast<std::size_t>(fi)].alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice R: access, utime and block-size queries (RPCS3 sys_fs.cpp) ----

DispatchResult PpuKernel::handle_fs_access(ppu::PpuState& s)
{
	// sys_fs_access(path, mode): RPCS3 leaves this a `todo` no-op that always
	// returns CELL_OK, so CellForge mirrors that (the arguments are not read).
	(void)s;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_utime(ppu::PpuState& s)
{
	// sys_fs_utime(path, CellFsUtimbuf* timep): the synthetic VFS has no
	// timestamps, so an existing file or directory simply succeeds. Root is
	// EISDIR, a missing name is ENOENT and a file used as a parent is ENOTDIR.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const u32 time_ptr = static_cast<u32>(s.gpr[4]);

	if (time_ptr == 0 || !s.mem.valid(time_ptr, kFsUtimbufSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (resolved.read_only)
	{
		s.gpr[3] = kCellErofs;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/")
	{
		s.gpr[3] = kCellEisdir;
		return DispatchResult::Continue;
	}
	const std::string parent = fs_parent_path(path);
	if (!parent.empty() && parent != "/" && find_fs_file(parent) >= 0)
	{
		s.gpr[3] = kCellEnotdir;
		return DispatchResult::Continue;
	}
	if (find_fs_file(path) < 0 && !fs_is_dir(path))
	{
		s.gpr[3] = kCellEnoent;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_fget_block_size(ppu::PpuState& s)
{
	// sys_fs_fget_block_size(fd, u64* sector, u64* block, u64* arg4, s32* flags):
	// descriptor-based; sector/block/arg4 are all 512 on the synthetic mount and
	// flags echoes the descriptor's CELL_FS_O_* bits. Unknown or directory
	// descriptors are EBADF.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u32 sector_ptr = static_cast<u32>(s.gpr[4]);
	const u32 block_ptr = static_cast<u32>(s.gpr[5]);
	const u32 arg4_ptr = static_cast<u32>(s.gpr[6]);
	const u32 flags_ptr = static_cast<u32>(s.gpr[7]);

	if (sector_ptr == 0 || !s.mem.valid(sector_ptr, 8) ||
	    block_ptr == 0 || !s.mem.valid(block_ptr, 8) ||
	    arg4_ptr == 0 || !s.mem.valid(arg4_ptr, 8) ||
	    flags_ptr == 0 || !s.mem.valid(flags_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	write_be_u64(s, sector_ptr, kFsSectorSize);
	write_be_u64(s, block_ptr, kFsBlockSize);
	write_be_u64(s, arg4_ptr, kFsSectorSize);
	write_be_u32(s, flags_ptr, static_cast<u32>(fs_fds_[xi].flags));
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_get_block_size(ppu::PpuState& s)
{
	// sys_fs_get_block_size(path, u64* sector, u64* block, u64* arg4): an exact
	// file reports 512/512/512; root and directories are EISDIR and a missing
	// name is ENOENT.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const u32 sector_ptr = static_cast<u32>(s.gpr[4]);
	const u32 block_ptr = static_cast<u32>(s.gpr[5]);
	const u32 arg4_ptr = static_cast<u32>(s.gpr[6]);

	if (sector_ptr == 0 || !s.mem.valid(sector_ptr, 8) ||
	    block_ptr == 0 || !s.mem.valid(block_ptr, 8) ||
	    arg4_ptr == 0 || !s.mem.valid(arg4_ptr, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}
	const ResolvedStoragePath resolved = storage_.resolve(path);
	if (!resolved.valid)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	path = resolved.path;

	if (path == "/")
	{
		s.gpr[3] = kCellEisdir;
		return DispatchResult::Continue;
	}
	if (find_fs_file(path) < 0)
	{
		s.gpr[3] = fs_is_dir(path) ? kCellEisdir : kCellEnoent;
		return DispatchResult::Continue;
	}
	write_be_u64(s, sector_ptr, kFsSectorSize);
	write_be_u64(s, block_ptr, kFsBlockSize);
	write_be_u64(s, arg4_ptr, kFsSectorSize);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice S: test, sync and fcntl (RPCS3 sys_fs.cpp) ----

DispatchResult PpuKernel::handle_fs_test(ppu::PpuState& s)
{
	// sys_fs_test(arg1, arg2, u32* fd_out, arg4, char* buf, u32 buf_size): copies
	// the descriptor's name into buf (NUL-terminated, truncated to buf_size).
	// The synthetic VFS stores the normalized guest path as the name.
	const u32 arg3_ptr = static_cast<u32>(s.gpr[5]);
	const u32 buf = static_cast<u32>(s.gpr[7]);
	const u32 buf_size = static_cast<u32>(s.gpr[8]);

	if (arg3_ptr == 0 || !s.mem.valid(arg3_ptr, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (buf_size != 0 && (buf == 0 || !s.mem.valid(buf, buf_size)))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u32 fd = read_be_u32(s, arg3_ptr);
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	if (buf_size == 0)
	{
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}

	const std::string& name = fs_files_[fs_fds_[xi].file].path;
	const u32 n = std::min<u32>(buf_size, static_cast<u32>(name.size()));
	if (n != 0)
	{
		std::memcpy(s.mem.ptr(buf), name.data(), n);
	}
	// A short name is already NUL-terminated; a truncated one gets a terminator
	// in the final byte (matching RPCS3's fall-through path).
	s.mem.ptr(buf)[n < buf_size ? n : buf_size - 1] = 0;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_fsync(ppu::PpuState& s)
{
	// sys_fs_fsync/sys_fs_fdatasync(fd): the in-memory VFS has nothing to flush,
	// but RPCS3 still rejects unknown/directory descriptors and read-only ones
	// (accmode == CELL_FS_O_RDONLY) with EBADF.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[xi].is_dir ||
	    (fs_fds_[xi].flags & kFsOAccmode) == kFsORdonly)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_fs_fcntl(ppu::PpuState& s)
{
	// sys_fs_fcntl(fd, op, arg, size). Only the mount-independent operations the
	// synthetic VFS can honour are modelled; every other op mirrors RPCS3's
	// fallback (trace) and returns CELL_OK.
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u32 op = static_cast<u32>(s.gpr[4]);
	const u32 arg = static_cast<u32>(s.gpr[5]);
	const u32 size = static_cast<u32>(s.gpr[6]);

	switch (op)
	{
	case kFsFCntlQuery04:
	{
		if (size > 4)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		if (arg == 0 || !s.mem.valid(arg, 4))
		{
			s.gpr[3] = kCellEfault;
			return DispatchResult::Continue;
		}
		write_be_u32(s, arg, 0);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	case kFsFCntlAllocInit:
	case kFsFCntlAllocNoZero:
	case kFsFCntlChangeSize:
	case kFsFCntlSetFakeSize:
	case kFsFCntlGetFakeSize:
		// Allocation/size hints are meaningless for the in-memory VFS.
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;

	case kFsFCntlReadWithOff:
	case kFsFCntlWriteWithOff:
	{
		if (size < kFsFCntlRwOpSize)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		if (arg == 0 || !s.mem.valid(arg, kFsFCntlRwOpSize))
		{
			s.gpr[3] = kCellEfault;
			return DispatchResult::Continue;
		}
		const s32 xi = find_fs_fd(fd);
		if (xi < 0 || fs_fds_[xi].is_dir)
		{
			s.gpr[3] = kCellEbadf;
			return DispatchResult::Continue;
		}
		KernelFsFd& f = fs_fds_[static_cast<std::size_t>(xi)];
		const bool writing = (op == kFsFCntlWriteWithOff);
		if (writing)
		{
			if ((f.flags & kFsOAccmode) == kFsORdonly || (f.flags & kFsOAppend) != 0)
			{
				s.gpr[3] = kCellEbadf;
				return DispatchResult::Continue;
			}
		}
		else if ((f.flags & kFsOWronly) != 0)
		{
			s.gpr[3] = kCellEbadf;
			return DispatchResult::Continue;
		}

		const u64 offset = read_be_u64(s, arg + kFsFCntlRwOffsetOff);
		const u64 nbytes = read_be_u64(s, arg + kFsFCntlRwSizeOff);
		const u32 buf = read_be_u32(s, arg + kFsFCntlRwBufOff);
		if (nbytes != 0 &&
		    (nbytes > 0xFFFFFFFFull || buf == 0 || !s.mem.valid(buf, static_cast<u32>(nbytes))))
		{
			write_be_u32(s, arg + kFsFCntlRwOutCodeOff, kCellEfault);
			write_be_u64(s, arg + kFsFCntlRwOutSizeOff, 0);
			s.gpr[3] = kCellOk;
			return DispatchResult::Continue;
		}

		if (!materialize_fs_file(f.file))
		{
			write_be_u32(s, arg + kFsFCntlRwOutCodeOff, kCellEnoent);
			write_be_u64(s, arg + kFsFCntlRwOutSizeOff, 0);
			s.gpr[3] = kCellOk;
			return DispatchResult::Continue;
		}
		KernelFsFile& file = fs_files_[f.file];
		u64 done = 0;
		if (writing)
		{
			file.data.resize(std::max<u64>(file.data.size(), offset + nbytes));
			std::memcpy(file.data.data() + offset, s.mem.cptr(buf),
			            static_cast<std::size_t>(nbytes));
			file.size = file.data.size();
			done = nbytes;
		}
		else if (offset < file.data.size())
		{
			done = std::min<u64>(nbytes, file.data.size() - offset);
			std::memcpy(s.mem.ptr(buf), file.data.data() + offset,
			            static_cast<std::size_t>(done));
		}
		write_be_u32(s, arg + kFsFCntlRwOutCodeOff, kCellOk);
		write_be_u64(s, arg + kFsFCntlRwOutSizeOff, done);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}

	case kFsFCntlGetFreeSize:
	{
		if (arg == 0 || !s.mem.valid(arg, kFsFCntlFreeSizeSize))
		{
			s.gpr[3] = kCellEfault;
			return DispatchResult::Continue;
		}
		// RPCS3 reports the dev_hdd0 mount at 40 GiB / block_size; CellForge uses
		// its uniform 512-byte block size (see kFsBlockSize).
		write_be_u32(s, arg + 0x1c, static_cast<u32>(kFsBlockSize));
		write_be_u64(s, arg + 0x20, (kFsHddCapacity - 1) / kFsBlockSize);
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}

	default:
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
}

// ---- Slice T: PRX module registry (RPCS3 sys_prx.cpp) ----

void PpuKernel::reset_prx()
{
	prx_modules_.clear();
	next_prx_id_ = kPrxModuleIdBase;
}

std::size_t PpuKernel::prx_module_count() const
{
	return prx_modules_.size();
}

const KernelPrxModule& PpuKernel::prx_module_at(std::size_t i) const
{
	return prx_modules_[i];
}

DispatchResult PpuKernel::handle_prx_load_module(ppu::PpuState& s)
{
	// sys_prx_load_module(path, flags, pOpt): registers a module backed by an
	// existing synthetic-VFS file and returns its id. CellForge has no firmware
	// and no SPRX relocator, so every load mirrors RPCS3's HLE branch
	// (hle_load): a module record is created from the name/path and its id
	// returned. RPCS3 validates flags first (any bit outside FIXEDADDR is
	// EINVAL; FIXEDADDR without a fixed-address segment is ENOSYS) and the file
	// open gets the last word (a directory is EISDIR, a missing file ENOENT).
	// `pOpt` is ignored, exactly as RPCS3 passes it `/*pOpt*/`. The registration
	// itself is the shared `prx_register_module` core used by the slice V
	// by_fd / list / memcontainer variants.
	const u32 path_ptr = static_cast<u32>(s.gpr[3]);
	const u64 flags = s.gpr[4];

	if (flags != 0)
	{
		if ((flags & kSysPrxLoadModuleFlagsInvalidMask) != 0)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		// Fixed-address allocation needs a PPC segment CellForge never sets.
		s.gpr[3] = kCellEnosys;
		return DispatchResult::Continue;
	}

	std::string path;
	if (!read_guest_cstr(s, path_ptr, path))
	{
		s.gpr[3] = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		return DispatchResult::Continue;
	}

	s.gpr[3] = prx_register_module(path, flags);
	return DispatchResult::Continue;
}

// PRX load core shared by sys_prx_load_module and the from-fd / memcontainer /
// list variants (RPCS3 `prx_load_module`): flags and the path get the same
// checks as the standalone handler, then a module with the path's basename is
// registered. Callers supply an already-read path; `prx_register_module`
// returns the new id, or a positive error code (0x8001xxxx) whose sign bit is
// set -- ids never reach that range, so a caller writes it straight to r3.
// `require_file` controls the synthetic-VFS existence checks: load-by-fd
// supplies an offset-suffixed view path that never exists as a file, so it
// proves existence through the open descriptor instead.
u32 PpuKernel::prx_register_module(const std::string& path, u64 flags, bool require_file)
{
	if (flags != 0)
	{
		if ((flags & kSysPrxLoadModuleFlagsInvalidMask) != 0)
		{
			return kCellEinval;
		}
		// Fixed-address allocation needs a PPC segment CellForge never sets.
		return kCellEnosys;
	}
	if (require_file)
	{
		if (fs_is_dir(path))
		{
			return kCellEisdir;
		}
		if (find_fs_file(path) < 0)
		{
			return kCellEnoent;
		}
	}

	std::string name = path;
	const std::size_t slash = name.rfind('/');
	if (slash != std::string::npos)
	{
		name.erase(0, slash + 1);
	}

	const u32 id = next_prx_id_++;
	prx_modules_.push_back(KernelPrxModule{id, std::move(name), std::move(path)});
	return id;
}

// ---- Slice U: PRX module lifecycle and introspection (RPCS3 sys_prx.cpp) ----
//
// _sys_prx_start_module/_sys_prx_stop_module follow RPCS3's two-phase option
// command protocol: cmd 1 fetches the module's start/stop entry and moves the
// module to STARTING/STOPPING; cmd 2 posts the entry result and commits
// STARTED/STOPPED. CellForge registers modules in HLE style, so cmd 1 reports
// entry 0 (no real entry point) and a resident cmd 2 just commits the state.
// _sys_prx_unload_module withdraws initialized or stopped modules (alive=false,
// state=destroyed) and reports NOT_REMOVABLE otherwise, exactly like RPCS3's
// idm::withdraw. get_module_list/info/id_by_name introspect the registry, and
// the no-arg _sys_prx_start/_sys_prx_stop are RPCS3 TODO no-ops.

// Index of the live module with `id`, or -1 (RPCS3 idm::get_unlocked).
static s32 find_prx_index(const std::vector<KernelPrxModule>& mods, u32 id)
{
	for (std::size_t i = 0; i < mods.size(); i++)
	{
		if (mods[i].alive && mods[i].id == id)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

// RPCS3 names the module backed by a file-view at `offset` "<name>_x%x"
// (lowercase hex, no leading zeros), e.g. "lib.sprx_14e"; `offset` 0 keeps the
// plain descriptor path. Reconstructs the same suffix without host formatting.
static std::string prx_path_with_offset(const std::string& base, u64 offset)
{
	std::string path = base;
	if (offset == 0)
	{
		return path;
	}
	path += "_x";
	char buf[16];
	std::size_t n = 0;
	u64 remaining = offset;
	do
	{
		const u64 digit = remaining & 0xf;
		buf[n++] = static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
		remaining >>= 4;
	}
	while (remaining != 0);
	while (n != 0)
	{
		path += buf[--n];
	}
	return path;
}

DispatchResult PpuKernel::handle_prx_start_module(ppu::PpuState& s)
{
	// _sys_prx_start_module(id, flags, pOpt): phase 1 (cmd 1) reports the start
	// entry (0 for HLE modules) and enters STARTING; phase 2 (cmd 2) commits
	// STARTED for SYS_PRX_RESIDENT or, for any other result, unloads the module
	// and returns that result, mirroring RPCS3 (`pOpt` may be a null/nonexistent
	// entry; only the option struct itself is required).
	const u32 id = static_cast<u32>(s.gpr[3]);
	const u32 opt = static_cast<u32>(s.gpr[5]);
	if (id == 0 || opt == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (!s.mem.valid(opt, 0x28)) // size + cmd + entry + res + entry2
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 idx = find_prx_index(prx_modules_, id);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	KernelPrxModule& m = prx_modules_[idx];
	const u32 cmd = static_cast<u32>(read_be_u64(s, opt + 8)) & 0xf;
	switch (cmd)
	{
	case 1:
		if (m.state == kPrxStateDestroyed)
		{
			s.gpr[3] = kCellEsrch;
			return DispatchResult::Continue;
		}
		if (m.state != kPrxStateInitialized)
		{
			s.gpr[3] = kCellPrxErrorError;
			return DispatchResult::Continue;
		}
		m.state = kPrxStateStarting;
		write_be_u64(s, opt + 0x10, 0); // no start entry (HLE module)
		if (read_be_u64(s, opt) != kSysPrxStartStopModuleOptionSize)
		{
			write_be_u64(s, opt + 0x20, 0); // no prologue entry either
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	case 2:
	{
		const u64 res = read_be_u64(s, opt + 0x18);
		if (res == kSysPrxResident)
		{
			if (m.state == kPrxStateStarting)
			{
				m.state = kPrxStateStarted;
				s.gpr[3] = kCellOk;
				return DispatchResult::Continue;
			}
			s.gpr[3] = kCellPrxErrorError;
			return DispatchResult::Continue;
		}
		if ((res & 0xffff'ffffu) != 0)
		{
			// SYS_PRX_NO_RESIDENT: stop, unload, and return the entry result.
			m.state = kPrxStateStopped;
			m.state = kPrxStateDestroyed;
			m.alive = false;
			s.gpr[3] = static_cast<u32>(static_cast<s32>(res));
			return DispatchResult::Continue;
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	default:
		s.gpr[3] = kCellPrxErrorError;
		return DispatchResult::Continue;
	}
}

DispatchResult PpuKernel::handle_prx_stop_module(ppu::PpuState& s)
{
	// _sys_prx_stop_module(id, flags, pOpt): mirrors RPCS3's state machine,
	// including the entry-reporting cmd 4 / stop-disable cmd 8 legacy cases.
	const u32 id = static_cast<u32>(s.gpr[3]);
	const u32 opt = static_cast<u32>(s.gpr[5]);
	const s32 idx = find_prx_index(prx_modules_, id);
	if (idx < 0)
	{
		s.gpr[3] = kCellEsrch;
		return DispatchResult::Continue;
	}
	if (opt == 0)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (!s.mem.valid(opt, 0x28))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	KernelPrxModule& m = prx_modules_[idx];
	const u32 cmd_full = static_cast<u32>(read_be_u64(s, opt + 8));
	const u32 cmd = cmd_full & 0xf;

	const auto state_error = [&](u32 st) -> u32
	{
		switch (st)
		{
		case kPrxStateInitialized: return kCellPrxErrorNotStarted;
		case kPrxStateStopped:     return kCellPrxErrorAlreadyStopped;
		case kPrxStateStopping:    return kCellPrxErrorAlreadyStopping;
		case kPrxStateStarting:    return kCellPrxErrorError;
		case kPrxStateDestroyed:   return kCellEsrch;
		default:                   return kCellPrxErrorError;
		}
	};

	switch (cmd)
	{
	case 1:
		if (m.state == kPrxStateStarted)
		{
			m.state = kPrxStateStopping;
			write_be_u64(s, opt + 0x10, 0); // no stop entry (HLE module)
			if (read_be_u64(s, opt) != kSysPrxStartStopModuleOptionSize)
			{
				write_be_u64(s, opt + 0x20, 0);
			}
			s.gpr[3] = kCellOk;
			return DispatchResult::Continue;
		}
		s.gpr[3] = state_error(m.state);
		return DispatchResult::Continue;
	case 2:
	{
		const u64 res = read_be_u64(s, opt + 0x18);
		if (res == kSysPrxResident)
		{
			if (m.state == kPrxStateStopping)
			{
				m.state = kPrxStateStopped;
				s.gpr[3] = kCellOk;
				return DispatchResult::Continue;
			}
			s.gpr[3] = kCellPrxErrorError;
			return DispatchResult::Continue;
		}
		if (res == kSysPrxNoResident)
		{
			s.gpr[3] = kCellPrxErrorCanNotStop;
			return DispatchResult::Continue;
		}
		s.gpr[3] = kCellOk; // unexpected value: nothing happens
		return DispatchResult::Continue;
	}
	case 4: // Get stop entry (and epilogue) functions
	case 8: // Disable stop function execution
		if (m.state != kPrxStateStarted)
		{
			s.gpr[3] = state_error(m.state);
			return DispatchResult::Continue;
		}
		if (cmd_full == 4u)
		{
			write_be_u64(s, opt + 0x10, 0);
			if (read_be_u64(s, opt) != kSysPrxStartStopModuleOptionSize)
			{
				write_be_u64(s, opt + 0x20, 0);
			}
		}
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	default:
		s.gpr[3] = kCellPrxErrorError;
		return DispatchResult::Continue;
	}
}

DispatchResult PpuKernel::handle_prx_unload_module(ppu::PpuState& s)
{
	// _sys_prx_unload_module(id, flags, pOpt): withdraws an initialized or
	// stopped module (RPCS3 `idm::withdraw`); any other state stays put.
	const u32 id = static_cast<u32>(s.gpr[3]);
	const s32 idx = find_prx_index(prx_modules_, id);
	if (idx < 0)
	{
		s.gpr[3] = kCellPrxErrorUnknownModule;
		return DispatchResult::Continue;
	}
	KernelPrxModule& m = prx_modules_[idx];
	if (m.state != kPrxStateInitialized && m.state != kPrxStateStopped)
	{
		s.gpr[3] = kCellPrxErrorNotRemovable;
		return DispatchResult::Continue;
	}
	m.state = kPrxStateDestroyed;
	m.alive = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_get_module_list(ppu::PpuState& s)
{
	// _sys_prx_get_module_list(flags, pInfo): without the 0x2 flag it is a
	// no-op; with it, live module ids fill `idlist` up to `max` (liblv2.sprx
	// hidden, as RPCS3 does) and `count` reports how many were written. A
	// non-0x20 option structure is left untouched (RPCS3 TODO returns OK).
	const u64 flags = s.gpr[3];
	const u32 info = static_cast<u32>(s.gpr[4]);
	if ((flags & 0x2) == 0)
	{
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}
	if (info == 0 || !s.mem.valid(info, kSysPrxGetModuleListOptionSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (read_be_u64(s, info) != kSysPrxGetModuleListOptionSize)
	{
		s.gpr[3] = kCellOk; // unknown structure: nothing happens
		return DispatchResult::Continue;
	}
	const u32 max = read_be_u32(s, info + 0x0c);
	const u32 idlist = read_be_u32(s, info + 0x14);
	u32 count = 0;
	if (max != 0)
	{
		if (idlist == 0 || !s.mem.valid(idlist, max * 4u))
		{
			s.gpr[3] = kCellEfault;
			return DispatchResult::Continue;
		}
		for (const KernelPrxModule& m : prx_modules_)
		{
			if (count >= max)
			{
				break;
			}
			if (!m.alive || m.path == kSysPrxLibLv2Path)
			{
				continue;
			}
			write_be_u32(s, idlist + count * 4u, m.id);
			count++;
		}
	}
	write_be_u32(s, info + 0x10, count);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_get_module_info(ppu::PpuState& s)
{
	// _sys_prx_get_module_info(id, flags, pOpt): fills a sys_prx_module_info_t
	// (0x48) or v2 (0x58). HLE modules carry no entry points or segments, so
	// those fields are empty and exports/imports are zero; the name is the
	// basename and `filename` (if supplied) receives the full guest path.
	const u32 id = static_cast<u32>(s.gpr[3]);
	const u32 opt = static_cast<u32>(s.gpr[5]);
	if (opt == 0 || !s.mem.valid(opt, kSysPrxModuleInfoOptionSize))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	if (read_be_u64(s, opt) != kSysPrxModuleInfoOptionSize)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	const u32 info = read_be_u32(s, opt + 8);
	if (info == 0 || !s.mem.valid(info, 8))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const u64 isize = read_be_u64(s, info);
	if (isize != kSysPrxModuleInfoSize && isize != kSysPrxModuleInfoV2Size)
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	if (!s.mem.valid(info, static_cast<u32>(isize)))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	const s32 idx = find_prx_index(prx_modules_, id);
	if (idx < 0)
	{
		s.gpr[3] = kCellPrxErrorUnknownModule;
		return DispatchResult::Continue;
	}
	const KernelPrxModule& m = prx_modules_[idx];

	// name[30] (8..0x25) + version[2] (0x26): zero-pad then copy the basename.
	const u32 name_ea = info + 8;
	std::memset(s.mem.ptr(name_ea), 0, 30u + 2u);
	const std::size_t n = std::min<std::size_t>(m.name.size(), kSysPrxModuleNameSize);
	std::memcpy(s.mem.ptr(name_ea), m.name.data(), n);

	write_be_u32(s, info + 0x28, 0); // modattribute
	write_be_u32(s, info + 0x2c, 0); // start_entry
	write_be_u32(s, info + 0x30, 0); // stop_entry
	write_be_u32(s, info + 0x34, 0); // all_segments_num
	const u32 filename = read_be_u32(s, info + 0x38);
	const u32 filename_size = read_be_u32(s, info + 0x3c);
	if (filename != 0 && filename_size != 0)
	{
		const std::size_t cap = std::min<std::size_t>(m.path.size(), filename_size);
		const std::size_t ncpy = std::min<std::size_t>(cap, std::max<std::size_t>(1, filename_size - 1));
		if (s.mem.valid(filename, static_cast<u32>(ncpy) + 1u))
		{
			std::memcpy(s.mem.ptr(filename), m.path.data(), ncpy);
			s.mem.ptr(filename)[ncpy] = 0;
		}
	}
	write_be_u32(s, info + 0x44, 0); // segments_num (no segments)
	if (isize == kSysPrxModuleInfoV2Size)
	{
		write_be_u32(s, info + 0x48, 0); // exports_addr
		write_be_u32(s, info + 0x4c, 0); // exports_size
		write_be_u32(s, info + 0x50, 0); // imports_addr
		write_be_u32(s, info + 0x54, 0); // imports_size
	}
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_get_module_id_by_name(ppu::PpuState& s)
{
	// _sys_prx_get_module_id_by_name(name, flags, pOpt): matches the module
	// basename (RPCS3 compares `module_info_name`); unreadable memory is EINVAL
	// and a miss is UNKNOWN_MODULE. pOpt/flags are ignored, as in RPCS3.
	const u32 name_ptr = static_cast<u32>(s.gpr[3]);
	std::string name;
	if (!read_guest_name(s, name_ptr, name))
	{
		s.gpr[3] = kCellEinval;
		return DispatchResult::Continue;
	}
	for (const KernelPrxModule& m : prx_modules_)
	{
		if (m.alive && m.name == name)
		{
			s.gpr[3] = m.id;
			return DispatchResult::Continue;
		}
	}
	s.gpr[3] = kCellPrxErrorUnknownModule;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_start(ppu::PpuState& s)
{
	// _sys_prx_start(): no arguments; RPCS3 TODO no-op returning OK.
	(void)s;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_stop(ppu::PpuState& s)
{
	// _sys_prx_stop(): no arguments; RPCS3 TODO no-op returning OK.
	(void)s;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

// ---- Slice V: PRX load variants, address->id lookup, ppu guid (RPCS3
// sys_prx.cpp) ----
//
// _sys_prx_load_module_by_fd / _on_memcontainer_by_fd resolve the descriptor
// first (EBADF) and otherwise register the module exactly like load_module;
// the RPCS3 "file view" naming (<name>_x<offset>) is preserved for a nonzero
// offset. The memcontainer variants are exact RPCS3 delegates that drop the
// container argument (CellForge modules never allocate). _load_module_list
// validates flags first (leaving the id list untouched on EINVAL/ENOSYS) and
// rolls back every previously loaded module, filling the whole id list with
// -1, when any element fails. id_by_address reports UNKNOWN_MODULE for every
// address because CellForge registers segment-less HLE modules. The no-arg
// sys_prx_get_ppu_guid is an RPCS3 TODO no-op returning OK.

DispatchResult PpuKernel::handle_prx_get_module_id_by_address(ppu::PpuState& s)
{
	// _sys_prx_get_module_id_by_address(addr): returns the id of the module
	// whose segments cover `addr`. CellForge registers HLE modules with no
	// segments, so the walk RPCS3 performs can never match and UNKNOWN_MODULE
	// is returned for every address -- the same result RPCS3 produces for an
	// unaddressable (or uncovered) address.
	const u32 addr = static_cast<u32>(s.gpr[3]);
	(void)addr;
	s.gpr[3] = kCellPrxErrorUnknownModule;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_load_module_by_fd(ppu::PpuState& s)
{
	// _sys_prx_load_module_by_fd(fd, offset, flags, pOpt): RPCS3 resolves the
	// descriptor before anything else (CELL_EBADF when it is missing or not a
	// file), then delegates to the shared load core with the descriptor's path,
	// suffixed "_x<offset>" when a nonzero view offset is requested. The
	// suffixed view is a subrange of the open file, so the shared core skips
	// its synthetic-VFS existence check (require_file = false).
	const u32 fd = static_cast<u32>(s.gpr[3]);
	const u64 offset = s.gpr[4];
	const u64 flags = s.gpr[5];

	const s32 xi = find_fs_fd(fd);
	if (xi < 0 || fs_fds_[static_cast<std::size_t>(xi)].is_dir)
	{
		s.gpr[3] = kCellEbadf;
		return DispatchResult::Continue;
	}

	const std::string& base = fs_files_[fs_fds_[static_cast<std::size_t>(xi)].file].path;
	s.gpr[3] = prx_register_module(prx_path_with_offset(base, offset), flags, false);
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_load_module_on_memcontainer_by_fd(ppu::PpuState& s)
{
	// _sys_prx_load_module_on_memcontainer_by_fd(fd, offset, mem_ct, flags,
	// pOpt): RPCS3 ignores the container and forwards straight to by_fd, so the
	// handler re-aligns flags into the by_fd slot and delegates.
	s.gpr[5] = s.gpr[6]; // flags
	return handle_prx_load_module_by_fd(s);
}

DispatchResult PpuKernel::handle_prx_load_module_list(ppu::PpuState& s)
{
	// _sys_prx_load_module_list(count, path_list, flags, pOpt, id_list):
	// RPCS3 validates flags up front and returns EINVAL/ENOSYS without touching
	// the id list, then loads each path. On the first failure it rolls back
	// every module loaded so far (the RPCS3 _sys_prx_unload_module sweep) and
	// fills the whole id list with -1 before returning that error.
	const s32 count = static_cast<s32>(s.gpr[3]);
	const u32 path_list = static_cast<u32>(s.gpr[4]);
	const u64 flags = s.gpr[5];
	const u32 id_list = static_cast<u32>(s.gpr[7]);

	if (flags != 0)
	{
		if ((flags & kSysPrxLoadModuleFlagsInvalidMask) != 0)
		{
			s.gpr[3] = kCellEinval;
			return DispatchResult::Continue;
		}
		// Fixed-address allocation needs a PPC segment CellForge never sets.
		s.gpr[3] = kCellEnosys;
		return DispatchResult::Continue;
	}

	if (count <= 0)
	{
		s.gpr[3] = kCellOk;
		return DispatchResult::Continue;
	}

	// Both arrays must live in guest memory for the whole list (a rollback also
	// needs to rewrite every id_list entry).
	const u32 bytes = 4u * static_cast<u32>(count);
	if (!s.mem.valid(path_list, bytes) || !s.mem.valid(id_list, bytes))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}

	for (s32 i = 0; i < count; i++)
	{
		const u32 path_ptr = read_be_u32(s, path_list + 4u * static_cast<u32>(i));
		std::string path;
		u32 result;
		if (!read_guest_cstr(s, path_ptr, path))
		{
			result = (path_ptr == 0 || !s.mem.valid(path_ptr, 1)) ? kCellEfault : kCellEinval;
		}
		else
		{
			result = prx_register_module(path, flags);
		}

		if ((result & 0x80000000u) != 0)
		{
			// Roll back the modules registered by earlier list entries.
			for (s32 j = 0; j < i; j++)
			{
				ppu::PpuState u{s.mem};
				u.gpr[3] = read_be_u32(s, id_list + 4u * static_cast<u32>(j));
				u.gpr[4] = 0;
				u.gpr[5] = 0;
				handle_prx_unload_module(u);
			}
			// RPCS3 memset(id_list, -1, count * 4).
			for (s32 j = 0; j < count; j++)
			{
				write_be_u32(s, id_list + 4u * static_cast<u32>(j), 0xffffffffu);
			}
			s.gpr[3] = result;
			return DispatchResult::Continue;
		}

		write_be_u32(s, id_list + 4u * static_cast<u32>(i), result);
	}

	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_load_module_list_on_memcontainer(ppu::PpuState& s)
{
	// _sys_prx_load_module_list_on_memcontainer(count, path_list, mem_ct,
	// flags, pOpt, id_list): RPCS3 ignores the container and forwards to the
	// list loader, so flags and id_list are re-aligned ("flags" into r5,
	// "id_list" from r8 into r7) and delegation handles the rest.
	s.gpr[5] = s.gpr[6]; // flags
	s.gpr[7] = s.gpr[8]; // id_list
	return handle_prx_load_module_list(s);
}

DispatchResult PpuKernel::handle_prx_get_ppu_guid(ppu::PpuState& s)
{
	// sys_prx_get_ppu_guid(): no arguments; RPCS3 TODO no-op returning OK.
	(void)s;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_prx_load_module_on_memcontainer(ppu::PpuState& s)
{
	// _sys_prx_load_module_on_memcontainer(path, mem_ct, flags, pOpt): same as
	// load_module; RPCS3 ignores the container and forwards straight to
	// prx_load_module. Re-align flags into the shared handler's slot.
	s.gpr[4] = s.gpr[5]; // flags
	return handle_prx_load_module(s);
}

KernelRunResult PpuKernel::run(ppu::PpuState& state, u64 max_steps)
{
	KernelRunResult total;

	// Build the scheduler table: thread id 0 is the primary (root) thread, a
	// copy of the caller's state. Its context is written back on return. A
	// fresh boot resets every kernel table, the synthetic VFS (empty disk) and
	// the virtual clock; `_sys_process_exit2` reuses `reset_run_state` alone so
	// its in-kernel reboot keeps the VFS and clock (see handle_process_exit2).
	reset_run_state();
	reset_fs();
	guest_time_ns_ = 0;
	next_host_tick_step_ = 0;
	stop_requested_ = false;
	gcm_frame_timing_.begin(rsx::host_now_ns());

	PpuVirtualThread primary{state.mem};
	copy_state(primary.ctx, state);
	primary.ctx.kernel = this;
	primary.id = 0;
	primary.pid = pid_;
	primary.priority = kDefaultThreadPriority;
	primary.primary = true;
	// The primary thread owns the top slice of the guest stack region (no SELF
	// process params to read, so the size is a fixed CellForge default).
	primary.stack_base = kStackRegionEnd - kPrimaryStackSize;
	primary.stack_size = kPrimaryStackSize;
	primary.ctx.gpr[1] = kStackRegionEnd;
	stack_cur_ = primary.stack_base;
	threads_.push_back(std::move(primary));
	ready_.push_back(0);

	std::array<u8, memory::kMaxWatchBytes> watch_before{};
	const bool watch_active = memory::capture_watch(state.mem, watch_ea_, watch_bytes_, watch_before);
	const u64 slice_steps = (!ppu_breakpoints_.empty() || !spu_breakpoints_.empty() || watch_active)
	                            ? 1ull
	                            : quantum_;

	auto ram_word = [&](u32 ea) {
		std::array<u8, memory::kMaxWatchBytes> bytes{};
		return memory::capture_watch(state.mem, ea, 4, bytes) ? memory::watch_word(bytes) : 0u;
	};
	auto report_watchpoint = [&](u32 pc, std::size_t thread_id) {
		if (!watch_active || !memory::watchpoint_changed(state.mem, watch_ea_, watch_bytes_, watch_before))
		{
			return false;
		}
		std::array<u8, memory::kMaxWatchBytes> watch_after{};
		memory::capture_watch(state.mem, watch_ea_, watch_bytes_, watch_after);
		total.debug_watchpoint_hit = true;
		total.debug_watchpoint_ea = watch_ea_;
		total.debug_watchpoint_before = memory::watch_word(watch_before);
		total.debug_watchpoint_after = memory::watch_word(watch_after);
		total.debug_watchpoint_pc = pc;
		total.debug_watchpoint_thread = thread_id;
		return true;
	};

	while (total.steps < max_steps)
	{
		if (stop_requested_)
		{
			// A host frame callback (frame cap, window close) asked for a clean
			// stop. This is not a step limit or a guest fault.
			total.stopped = true;
			total.halted = true;
			break;
		}
		if (gcm_vblank_handler_ea_ != 0 && gcm_next_vblank_ns_ != 0 &&
		    guest_time_ns_ >= gcm_next_vblank_ns_)
		{
			service_gcm_vblank(threads_[0].ctx);
		}
		wake_due_sleepers();
		pump_interrupts();
		if (ready_.empty())
		{
			// No runnable thread remains. A real console would keep advancing
			// toward the next VBlank or sleep deadline, so fast-forward the
			// virtual clock to the earliest pending event before declaring a
			// deadlock.
			u64 next_event_ns = ~u64{0};
			if (gcm_vblank_handler_ea_ != 0)
			{
				if (gcm_next_vblank_ns_ == 0)
				{
					gcm_next_vblank_ns_ = guest_time_ns_ + gcm_vblank_period_ns_;
				}
				next_event_ns = std::min(next_event_ns, gcm_next_vblank_ns_);
			}
			for (const PpuVirtualThread& t : threads_)
			{
				if (t.sleeping)
				{
					next_event_ns = std::min(next_event_ns, t.sleep_until_ns);
				}
			}
			if (next_event_ns != ~u64{0})
			{
				if (guest_time_ns_ < next_event_ns)
				{
					guest_time_ns_ = next_event_ns;
					fire_due_timers();
				}
				wake_due_sleepers();
				if (gcm_vblank_handler_ea_ != 0 &&
				    guest_time_ns_ >= gcm_next_vblank_ns_)
				{
					service_gcm_vblank(threads_[0].ctx);
				}
				if (!ready_.empty())
				{
					continue;
				}
			}
			if (!total.exited)
			{
				total.deadlock = true;
				total.halted = true;
			}
			break;
		}

		// Host work is interleaved between slices, not inside one, so it can
		// never change how many instructions a guest retires before its next
		// syscall. The step gate keeps it bounded for both fast and slow guests.
		if (host_tick_ && total.steps >= next_host_tick_step_)
		{
			host_tick_();
			next_host_tick_step_ = total.steps + kHostTickStepInterval;
		}

		for (const u32 idx : ready_)
		{
			if (idx != current_ && threads_[idx].ready_age < threads_[idx].priority)
			{
				threads_[idx].ready_age++;
			}
		}
		current_ = pick_next_ready();
		threads_[current_].ready_age = 0;
		ppu::PpuState& tctx = threads_[current_].ctx;
		// Host attachment for module exports reached through this thread. The
		// context is refreshed on every quantum because a child thread starts
		// with none and `current_` changes as the scheduler rotates.
		tctx.kernel = this;

		const u64 budget = std::min(slice_steps, max_steps - total.steps);

		if (!ppu_breakpoints_.empty() &&
		    std::find(ppu_breakpoints_.begin(), ppu_breakpoints_.end(), tctx.nia) != ppu_breakpoints_.end())
		{
			total.debug_breakpoint_hit = true;
			total.debug_breakpoint_is_spu = false;
			total.debug_breakpoint_pc = tctx.nia;
			total.debug_breakpoint_word = ram_word(tctx.nia);
			total.debug_breakpoint_thread = threads_[current_].id;
			total.final_pc = tctx.nia;
			break;
		}
		bool spu_breakpoint_hit = false;
		for (std::size_t index = 0; index < spus_.size(); ++index)
		{
			KernelSpu& spu = spus_[index];
			if (spu.alive && spu.state != nullptr && !spu.state->halted &&
			    (spu.state->status & spu::kSpuStatusRunning) && !spu_breakpoints_.empty() &&
			    std::find(spu_breakpoints_.begin(), spu_breakpoints_.end(), spu.state->pc) !=
			        spu_breakpoints_.end())
			{
				total.debug_breakpoint_hit = true;
				total.debug_breakpoint_is_spu = true;
				total.debug_breakpoint_pc = spu.state->pc;
				total.debug_breakpoint_word = spu.state->ls.read_word(spu.state->pc);
				total.debug_breakpoint_thread = index;
				spu_breakpoint_hit = true;
				break;
			}
		}
		if (spu_breakpoint_hit)
		{
			total.final_pc = tctx.nia;
			break;
		}

		// Step all running SPUs for this quantum slice. Do not create threads;
		// a batch stepper is the correct minimal model for the existing tests.
		if (!spus_.empty())
		{
			// Step only SPUs that have actually been told to run (a `SPU_RunCntl` RUN
			// write or a proxy START), not merely alive ones. `spu_run` would
			// otherwise auto-start on entry, which quietly makes every idle slot run
			// its (possibly zeroed) local store on the first slice -- and, once a
			// RunCntl stop is synchronous, would resurrect an SPU the stop had just
			// stopped. RUNNING is the reference's own gate: the SPU thread only runs
			// while the control register holds a RUN request.
			for (std::size_t index = 0; index < spus_.size(); ++index)
			{
				KernelSpu& spu = spus_[index];
				if (spu.alive && spu.state != nullptr && !spu.state->halted &&
				    (spu.state->status & spu::kSpuStatusRunning))
				{
					// The decrementer counts against the guest's virtual clock, the
					// same timebase the PPU timers use, so an SPU that runs for a
					// quantum sees time advance with it.
					spu.state->dec_step_ns = step_time_ns_;
					spu.state->publish_timebase(guest_time_ns_);
					spu.state->trace = &trace_;
					spu.state->trace_slot = static_cast<u32>(index);
					const spu::SpuDmaCounters dma_before = spu.state->dma_counters;
					u64 hle_steps = 0;
					const bool hle_handled = spu.spurs_hle && handle_spurs_hle(spu, hle_steps);
					const spu::SpuRunResult spu_part =
					    hle_handled ? spu::SpuRunResult{} : spu::spu_run(*spu.state, budget, &trace_, static_cast<u32>(index));
					++performance_.spu_slices;
					performance_.spu_steps += hle_handled ? hle_steps : spu_part.steps;
					performance_.spu_dma_get_bytes += spu.state->dma_counters.get_bytes - dma_before.get_bytes;
					performance_.spu_dma_put_bytes += spu.state->dma_counters.put_bytes - dma_before.put_bytes;
					performance_.spu_dma_zero_bytes += spu.state->dma_counters.zero_bytes - dma_before.zero_bytes;
					performance_.spu_dma_transfers += spu.state->dma_counters.transfers - dma_before.transfers;
					performance_.spu_dma_faults += spu.state->dma_counters.faults - dma_before.faults;
					if (spu.state->memory_fault)
					{
						total.memory_fault = true;
					}
					active_spu_ = index;
				}
			}
		}

		// Guest timebase, sampled once per slice. Real hardware ticks at
		// kTimebaseFrequency regardless of instruction flow; here the virtual
		// clock plus retired instructions provides a monotonic, deterministic
		// source. Without this, mftb-based spin loops never observe a non-zero
		// low word and retire the entire step budget.
		tctx.timebase = (guest_time_ns_ * kTimebaseFrequency) / 1'000'000'000ull +
		                total.steps;

		const u32 slice_pc = tctx.nia;
		const u32 ppu_trace_id = static_cast<u32>(threads_[current_].id);
		++performance_.ppu_slices;
		const ppu::PpuRunResult part = ppu::ppu_run(tctx, budget, &trace_, ppu_trace_id);
		total.steps += part.steps;
		total.illegal = part.illegal;

		if (report_watchpoint(slice_pc, threads_[current_].id))
		{
			break;
		}

		if (step_time_ns_ != 0 && part.steps != 0)
		{
			// Optional deterministic clock: advance with retired instructions.
			guest_time_ns_ += static_cast<u64>(part.steps) * step_time_ns_;
			fire_due_timers();
			wake_due_sleepers();
		}

		if (part.blocked)
		{
			// A far jump parked this thread (e.g. sys_lwcond_wait). `nia` is
			// already at the continuation; a wake will re-ready it.
			++performance_.sync_blocks;
			remove_current_from_ready();
			continue;
		}

		if (part.illegal)
		{
			total.fetch_fault = part.fetch_fault;
			total.memory_fault = part.memory_fault;
			total.illegal_pc = part.illegal_pc;
			total.illegal_word = part.illegal_word;
			total.illegal_lr = tctx.lr;
			total.illegal_ctr = tctx.ctr;
			total.illegal_sp = tctx.gpr[1];
			total.halted = true;
			break;
		}
		if (part.step_limit)
		{
			if (total.steps >= max_steps)
			{
				total.step_limit = true;
				break;
			}
			// Quantum slice fully consumed by a running thread: rotate so
			// equal-priority peers get a turn.
			rotate_current();
			continue;
		}
		if (!part.halted || tctx.syscall == 0 || tctx.trap)
		{
			// Thread stopped on its own or via a trap: not a serviced syscall.
			total.halted = true;
			break;
		}

		total.syscall_id = static_cast<u32>(tctx.syscall);
		const u32 syscall_pc = tctx.nia;
		const std::size_t syscall_thread = threads_[current_].id;
		const DispatchOutcome out = dispatch(tctx);
		std::ostringstream syscall_detail;
		if (const SyscallEntry* entry = lookup(total.syscall_id))
		{
			syscall_detail << entry->name;
		}
		else
		{
			syscall_detail << "unknown";
		}
		syscall_detail << " r3=0x" << std::hex << tctx.gpr[3] << " r4=0x" << tctx.gpr[4]
		               << " r5=0x" << tctx.gpr[5] << " r6=0x" << tctx.gpr[6];
		trace_.record(debug::Stream::Syscall, total.syscall_id, syscall_pc,
		              static_cast<u32>(syscall_thread), out.handled ? 1 : 0,
		              syscall_detail.str());
		if (!out.handled)
		{
			total.unhandled_syscall = true;
			total.halted = true;
			break;
		}

		// `dispatch` may push a thread and reallocate `threads_`, so the
		// context is re-bound here instead of carrying `tctx` across it.
		ppu::PpuState& res = threads_[current_].ctx;
		res.syscall = 0;

		switch (out.result)
		{
		case DispatchResult::Continue:
			// Resume after the serviced `sc`: nia still points at the sc word.
			res.nia += 4;
			res.halted = false;
			break;
		case DispatchResult::ThreadYield:
			res.nia += 4;
			res.halted = false;
			++performance_.sync_yields;
			rotate_current();
			break;
		case DispatchResult::ThreadExit:
			// The handler already completed the thread's joiners.
			remove_current_from_ready();
			break;
		case DispatchResult::Blocked:
			// nia stays at the sc word; the join completion resumes us.
			++performance_.sync_blocks;
			remove_current_from_ready();
			break;
		case DispatchResult::ProcessExit:
			total.exited = true;
			total.exit_code = exit_code_;
			break;
		case DispatchResult::Reboot:
			// `_sys_process_exit2` replaced the entire run state: the fresh
			// primary thread (index 0) waits in `ready_` at the new image's
			// entry. Nothing to resume here -- `nia` already points at it and
			// the next loop pass runs the rebooted program. (Note: do not
			// fall through -- the old program's sc must not be advanced.)
			break;
		case DispatchResult::InterruptEoi:
			res.halted = false;
			rotate_current();
			break;
		}
		if (report_watchpoint(syscall_pc, syscall_thread))
		{
			break;
		}
		if (total.exited)
		{
			break;
		}
	}
	if (total.steps >= max_steps && !total.exited && !total.halted && !total.unhandled_syscall &&
	    !total.debug_breakpoint_hit && !total.debug_watchpoint_hit)
	{
		total.step_limit = true;
	}

	// Reflect the primary thread's final context back into the caller's state.
	copy_state(state, threads_[0].ctx);
	if (current_ < threads_.size())
	{
		total.final_pc = threads_[current_].ctx.nia;
	}
	gcm_frame_timing_.finish(rsx::host_now_ns());
	performance_.ppu_steps = total.steps;
	performance_.guest_time_ns = guest_time_ns_;
	return total;
}

u32 PpuKernel::pid() const
{
	return pid_;
}

void PpuKernel::set_pid(u32 pid)
{
	pid_ = pid;
}

u32 PpuKernel::current_pid() const
{
	// The pid of the executing thread. A bare kernel (dispatch outside `run`)
	// has no scheduler table, so it reports the kernel's own process id.
	return threads_.empty() ? pid_ : threads_[current_].pid;
}

u32 PpuKernel::current_thread_id() const
{
	// A bare kernel has no scheduler table; module calls through it are not
	// executing a guest thread, so there is no id to report.
	if (threads_.empty() || current_ >= threads_.size())
	{
		return 0;
	}
	return threads_[current_].id;
}

std::size_t PpuKernel::process_count() const
{
	return processes_.size();
}

const PpuProcess& PpuKernel::process_at(std::size_t i) const
{
	return processes_.at(i);
}

s32 PpuKernel::find_process(u32 pid) const
{
	for (std::size_t i = 0; i < processes_.size(); ++i)
	{
		if (processes_[i].pid == pid)
		{
			return static_cast<s32>(i);
		}
	}
	return -1;
}

void PpuKernel::mark_process_exited(u32 pid, s32 status)
{
	// Marks a non-root process terminated. Waiter wakeups (wait_for_child) are
	// owned by the spawn-model wait mechanism.
	if (pid == pid_)
	{
		return;
	}
	const s32 idx = find_process(pid);
	if (idx < 0)
	{
		return;
	}
	PpuProcess& p = processes_[static_cast<std::size_t>(idx)];
	p.alive = false;
	p.exit_status = status;
	complete_process_waits(pid, status);
}

void PpuKernel::complete_process_waits(u32 dead_pid, s32 status)
{
	// Process `dead_pid` just died: write its exit status into every blocked
	// waiter's guest out-pointer and make those waiters runnable again.
	for (std::size_t j = 0; j < threads_.size(); j++)
	{
		PpuVirtualThread& w = threads_[j];
		if (!w.wait_child_active || w.wait_child_pid != dead_pid)
		{
			continue;
		}
		if (w.wait_status_ea != 0 && !write_be_u64(w.ctx, w.wait_status_ea,
		                                           static_cast<u64>(static_cast<s64>(status))))
		{
			w.ctx.gpr[3] = kCellEfault;
		}
		else
		{
			w.ctx.gpr[3] = kCellOk;
		}
		w.ctx.nia += 4;
		w.ctx.syscall = 0;
		w.ctx.halted = false;
		w.wait_child_active = false;
		w.wait_child_pid = 0;
		w.wait_status_ea = 0;
		ready_.push_back(static_cast<u32>(j));
	}
}

void PpuKernel::set_spawn_image(std::vector<u8> bytes, std::string name)
{
	spawn_image_ = std::move(bytes);
	spawn_image_name_ = std::move(name);
}

bool PpuKernel::has_spawn_image() const
{
	return !spawn_image_.empty();
}

const std::vector<u8>& PpuKernel::spawn_image() const
{
	return spawn_image_;
}

const std::string& PpuKernel::spawn_image_name() const
{
	return spawn_image_name_;
}

// ==== sys_game services (RPCS3 `Emu/Cell/lv2/sys_game.cpp`) ====

DispatchResult PpuKernel::handle_game_watchdog_start(ppu::PpuState& s)
{
	// _sys_game_watchdog_start(u32 timeout): rpcs3 arms a background LV2
	// watchdog that restarts the game when its timer expires and never fires
	// for a running game. CellForge runs synchronously with no background
	// threads, so the observable contract is the state machine (rpcs3's
	// `watchdog_t::control_t`): arming while already active is EABORT, and the
	// timeout is scaled ms -> ns before the 64-byte alignment rpcs3 applies.
	const u64 timeout = (static_cast<u64>(s.gpr[3]) * kGameWatchdogTimeoutScale) &
	                    kGameWatchdogAlignmentMask;
	if (watchdog_active_)
	{
		s.gpr[3] = kCellEabort;
		return DispatchResult::Continue;
	}
	watchdog_needs_restart_ = true;
	watchdog_active_ = true;
	watchdog_timeout_ns_ = timeout;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_watchdog_stop(ppu::PpuState& s)
{
	// _sys_game_watchdog_stop(): disarms the watchdog. rpcs3 ignores whether it
	// was armed and always returns CELL_OK.
	watchdog_active_ = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_watchdog_clear(ppu::PpuState& s)
{
	// _sys_game_watchdog_clear(): rpcs3's watchdog worker thread drains
	// `needs_restart` (the timer restarts) when it observes the flag. CellForge
	// has no such thread, so the clear itself carries out the drain -- keeping
	// the worker's EABORT-while-idle guard while making the happy path
	// reachable. Without the drain, arming would stay "needs restart" forever.
	if (!watchdog_active_)
	{
		s.gpr[3] = kCellEabort;
		return DispatchResult::Continue;
	}
	watchdog_needs_restart_ = false;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_set_system_sw_version(ppu::PpuState& s)
{
	// _sys_game_set_system_sw_version(u64 version): ROOT-gated in rpcs3
	// (CELL_ENOSYS without root permission). CellForge defaults to a plain game
	// with no root; hosts grant it via set_root_permission.
	if (!root_perm_)
	{
		s.gpr[3] = kCellEnosys;
		return DispatchResult::Continue;
	}
	system_sw_version_ = s.gpr[3];
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_get_system_sw_version(ppu::PpuState& s)
{
	// _sys_game_get_system_sw_version(): always readable (rpcs3 has no gate).
	s.gpr[3] = system_sw_version_;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_get_temperature(ppu::PpuState& s)
{
	// sys_game_get_temperature: RPCS3 NULL_FUNC -- logs and returns CELL_OK
	// without touching any out-param.
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_board_storage_read(ppu::PpuState& s)
{
	// _sys_game_board_storage_read(u8* buffer, u8* status): copies the 16-byte
	// board-storage flash window (rpcs3's v128, seeded 0xFF) into the guest
	// buffer and writes 0x00 to the status byte. Either null pointer is EFAULT.
	const u32 buffer = static_cast<u32>(s.gpr[3]);
	const u32 status = static_cast<u32>(s.gpr[4]);
	if (buffer == 0 || status == 0 ||
	    !s.mem.valid(buffer, kGameBoardStorageSize) || !s.mem.valid(status, 1))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::memcpy(s.mem.ptr(buffer), board_storage_.data(), kGameBoardStorageSize);
	*s.mem.ptr(status) = 0x00;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_board_storage_write(ppu::PpuState& s)
{
	// _sys_game_board_storage_write(u8* buffer, u8* status): stores the 16-byte
	// flash window from the guest buffer and writes 0x00 to the status byte.
	// Either null pointer is EFAULT.
	const u32 buffer = static_cast<u32>(s.gpr[3]);
	const u32 status = static_cast<u32>(s.gpr[4]);
	if (buffer == 0 || status == 0 ||
	    !s.mem.valid(buffer, kGameBoardStorageSize) || !s.mem.valid(status, 1))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	std::memcpy(board_storage_.data(), s.mem.cptr(buffer), kGameBoardStorageSize);
	*s.mem.ptr(status) = 0x00;
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

DispatchResult PpuKernel::handle_game_get_rtc_status(ppu::PpuState& s)
{
	// _sys_game_get_rtc_status(s32* status): writes the rtc status (0) into the
	// out-param; a null pointer is EFAULT.
	const u32 status = static_cast<u32>(s.gpr[3]);
	if (status == 0 || !s.mem.valid(status, 4))
	{
		s.gpr[3] = kCellEfault;
		return DispatchResult::Continue;
	}
	write_be_u32(s, status, 0);
	s.gpr[3] = kCellOk;
	return DispatchResult::Continue;
}

void PpuKernel::set_title_id(std::string id)
{
	title_id_ = std::move(id);
}

const std::string& PpuKernel::title_id() const
{
	return title_id_;
}

void PpuKernel::set_root_permission(bool root)
{
	root_perm_ = root;
}

bool PpuKernel::root_permission() const
{
	return root_perm_;
}

bool PpuKernel::watchdog_active() const
{
	return watchdog_active_;
}

u64 PpuKernel::watchdog_timeout() const
{
	return watchdog_timeout_ns_;
}

u64 PpuKernel::system_sw_version() const
{
	return system_sw_version_;
}

const std::array<u8, kGameBoardStorageSize>& PpuKernel::board_storage() const
{
	return board_storage_;
}

s32 PpuKernel::exit_code() const
{
	return exit_code_;
}

void PpuKernel::set_exit_code(s32 code)
{
	exit_code_ = code;
}

u32 PpuKernel::process_sdk_version() const
{
	return process_sdk_version_;
}

void PpuKernel::set_process_sdk_version(u32 v)
{
	process_sdk_version_ = v;
}

void PpuKernel::set_quantum(u64 steps)
{
	quantum_ = steps > 0 ? steps : 1;
}

u64 PpuKernel::quantum() const
{
	return quantum_;
}

std::size_t PpuKernel::thread_count() const
{
	return threads_.size();
}

std::string PpuKernel::thread_state_summary() const
{
	std::ostringstream out;
	out << "scheduler: threads=" << threads_.size() << " ready=" << ready_.size()
	    << " current=" << current_ << '\n';
	for (std::size_t i = 0; i < threads_.size(); ++i)
	{
		const PpuVirtualThread& t = threads_[i];
		std::string name;
		for (const char c : t.name)
		{
			if (c == '\0')
			{
				break;
			}
			name.push_back(c);
		}
		out << "thread " << i << ": id=" << t.id << " name=\"" << name
		    << "\" primary=" << (t.primary ? 1 : 0)
		    << " exited=" << (t.exited ? 1 : 0)
		    << " started=" << (t.started ? 1 : 0)
		    << " halted=" << (t.ctx.halted ? 1 : 0)
		    << " pc=0x" << std::hex << t.ctx.nia
		    << " lr=0x" << t.ctx.lr
		    << " syscall=" << std::dec << t.ctx.syscall
		    << " r3=0x" << std::hex << t.ctx.gpr[3]
		    << " r4=0x" << t.ctx.gpr[4]
		    << " r5=0x" << t.ctx.gpr[5]
		    << " r6=0x" << t.ctx.gpr[6]
		    << " r28=0x" << std::hex << t.ctx.gpr[28]
		    << " r29=0x" << t.ctx.gpr[29]
		    << " r30=0x" << t.ctx.gpr[30]
		    << " r31=0x" << t.ctx.gpr[31]
		    << " join=" << std::dec << (t.join_active ? 1 : 0)
		    << " wait_child=" << (t.wait_child_active ? 1 : 0) << '\n';
	}
	out << "gcm: vblank_count=" << gcm_vblank_count_
	    << " next_vblank_ns=" << gcm_next_vblank_ns_
	    << " guest_ns=" << guest_time_ns_ << '\n';
	for (const KernelSem& sem : semaphores_)
	{
		out << "semaphore: id=" << sem.id << " alive=" << (sem.alive ? 1 : 0)
		    << " count=" << sem.count << " max=" << sem.max
		    << " waiters=" << sem.waiters.size() << '\n';
	}
	for (const KernelCond& cond : conds_)
	{
		out << "cond: id=" << cond.id << " alive=" << (cond.alive ? 1 : 0)
		    << " mutex=" << cond.mutex_id
		    << " waiters=" << cond.waiters.size() << '\n';
	}
	return out.str();
}

std::string PpuKernel::thread_dump() const
{
	constexpr std::size_t kMaxPpuThreads = 32;
	constexpr std::size_t kMaxSpus = 8;
	std::ostringstream out;
	out << "threads: total=" << std::dec << threads_.size() << " ready=" << ready_.size()
	    << " current=" << current_ << '\n';
	const std::size_t ppu_count = std::min(threads_.size(), kMaxPpuThreads);
	for (std::size_t i = 0; i < ppu_count; ++i)
	{
		const PpuVirtualThread& t = threads_[i];
		std::string name;
		for (const char c : t.name)
		{
			if (c == '\0')
			{
				break;
			}
			name.push_back(c);
		}
		out << "ppu " << i << ": id=" << std::dec << t.id << " pid=" << t.pid
		    << " name=\"" << name << "\" primary=" << (t.primary ? 1 : 0)
		    << " exited=" << (t.exited ? 1 : 0) << " started=" << (t.started ? 1 : 0)
		    << " blocked=" << (t.ctx.halted ? 1 : 0) << " priority=" << t.priority
		    << " pc=0x" << std::hex << std::setw(8) << std::setfill('0') << t.ctx.nia
		    << " lr=0x" << std::setw(8) << t.ctx.lr
		    << " r3=0x" << std::setw(8) << t.ctx.gpr[3]
		    << " r4=0x" << std::setw(8) << t.ctx.gpr[4]

		    << " r5=0x" << std::setw(8) << t.ctx.gpr[5]
		    << " r7=0x" << std::setw(8) << t.ctx.gpr[7]
		    << " r8=0x" << std::setw(8) << t.ctx.gpr[8]
		    << " r30=0x" << std::setw(8) << t.ctx.gpr[30]
		    << " r31=0x" << std::setw(8) << t.ctx.gpr[31]
		    << " syscall=" << std::dec << t.ctx.syscall << '\n';
	}
	if (threads_.size() > ppu_count)
	{
		out << "ppu: " << (threads_.size() - ppu_count) << " more thread(s) omitted\n";
	}

	std::size_t live_spus = 0;
	for (const KernelSpu& spu : spus_)
	{
		if (spu.alive && spu.state != nullptr)
		{
			++live_spus;
		}
	}
	out << "spus: total=" << std::dec << spus_.size() << " live=" << live_spus << '\n';
	const std::size_t spu_count = std::min(spus_.size(), kMaxSpus);
	for (std::size_t i = 0; i < spu_count; ++i)
	{
		const KernelSpu& spu = spus_[i];
		out << "spu " << i << ": id=" << std::dec << spu.id << " alive=" << (spu.alive ? 1 : 0)
		    << " isolated=" << (spu.isolated ? 1 : 0);
		if (spu.alive && spu.state != nullptr)
		{
			out << " pc=0x" << std::hex << std::setw(8) << std::setfill('0') << spu.state->pc
			    << " halted=" << std::dec << (spu.state->halted ? 1 : 0)
			    << " running=" << ((spu.state->status & spu::kSpuStatusRunning) ? 1 : 0)
			    << " signal=" << spu.state->signal_code;
		}
		out << '\n';
	}
	if (spus_.size() > spu_count)
	{
		out << "spu: " << (spus_.size() - spu_count) << " more slot(s) omitted\n";
	}
	out << "event_flags: total=" << std::dec << event_flags_.size() << '\n';
	for (const auto& f : event_flags_)
	{
		out << "ef " << f.id << ": pat=0x" << std::hex << f.pattern << " pend=0x" << f.pending_bits << " pc=" << std::dec << f.pending_count << " waiters=" << f.waiters.size();
		for (const auto& w : f.waiters) out << " t" << w.thread;
		out << '\n';
	}
	return out.str();
}

void PpuKernel::set_debug_options(const KernelDebugOptions& options)
{
	ppu_breakpoints_ = options.ppu_breakpoints;
	spu_breakpoints_ = options.spu_breakpoints;
	watch_ea_ = options.watch_ea;
	watch_bytes_ = options.watch_bytes;
	trace_ = debug::TraceRecorder(options.trace);
}

const debug::TraceRecorder& PpuKernel::debug_trace() const
{
	return trace_;
}

std::string PpuKernel::ppu_state_dump(std::size_t instruction_count) const
{
	std::ostringstream out;
	if (threads_.empty())
	{
		out << "ppu: no active thread\n";
		return out.str();
	}

	const std::size_t index = current_ < threads_.size() ? current_ : 0;
	const PpuVirtualThread& thread = threads_[index];
	const ppu::PpuState& s = thread.ctx;
	std::string name;
	for (const char c : thread.name)
	{
		if (c == '\0')
		{
			break;
		}
		name.push_back(c);
	}

	out << "ppu thread: id=" << std::dec << thread.id << " name=\"" << name
	    << "\" primary=" << (thread.primary ? 1 : 0) << " exited=" << (thread.exited ? 1 : 0)
	    << " started=" << (thread.started ? 1 : 0) << " halted=" << (s.halted ? 1 : 0)
	    << " illegal=" << (s.illegal ? 1 : 0) << " trap=" << (s.trap ? 1 : 0) << '\n';
	out << "nia=0x" << std::hex << std::setw(16) << std::setfill('0') << s.nia
	    << " lr=0x" << std::setw(16) << s.lr
	    << " ctr=0x" << std::setw(16) << s.ctr
	    << " cr=0x" << std::setw(8) << s.cr
	    << " xer=0x" << std::setw(8) << s.xer
	    << " fpscr=0x" << std::setw(8) << s.fpscr << '\n';
	out << "msr=0x" << std::setw(8) << s.msr
	    << " srr0=0x" << std::setw(8) << s.srr0
	    << " srr1=0x" << std::setw(8) << s.srr1
	    << " dar=0x" << std::setw(8) << s.dar
	    << " dsisr=0x" << std::setw(8) << s.dsisr
	    << " dec=0x" << std::setw(16) << s.dec
	    << " timebase=0x" << std::setw(16) << s.timebase
	    << " vrsave=0x" << std::setw(8) << s.vrsave
	    << " syscall=" << std::dec << s.syscall << '\n';
	out << "gprs:\n";
	for (std::size_t i = 0; i < s.gpr.size(); ++i)
	{
		out << " r" << std::dec << i << "=0x" << std::hex << std::setw(16) << std::setfill('0')
		    << s.gpr[i];
		out << ((i % 4 == 3) ? '\n' : ' ');
	}
	out << "instructions:\n";
	std::uint64_t address = s.nia;
	for (std::size_t i = 0; i < instruction_count; ++i, address += 4)
	{
		std::uint32_t word = 0;
		const bool valid = s.mem.valid(static_cast<std::uint32_t>(address), 4);
		if (valid)
		{
			s.mem.read_u32(static_cast<std::uint32_t>(address), word);
		}
		out << " 0x" << std::hex << std::setw(8) << std::setfill('0')
		    << static_cast<std::uint32_t>(address) << ": ";
		if (valid)
		{
			out << "0x" << std::setw(8) << word << ' ' << ppu::ppu_disassemble(word, address);
		}
		else
		{
			out << "????????";
		}
		out << '\n';
	}
	return out.str();
}

std::string PpuKernel::spu_state_dump(std::size_t instruction_count) const
{
	std::ostringstream out;
	if (spus_.empty())
	{
		out << "spu: no active thread\n";
		return out.str();
	}
	bool any = false;
	for (std::size_t index = 0; index < spus_.size(); ++index)
	{
		const KernelSpu& spu = spus_[index];
		if (!spu.alive || spu.state == nullptr)
		{
			continue;
		}
		any = true;
		out << "spu thread: id=" << std::dec << spu.id << " alive=" << (spu.alive ? 1 : 0)
		    << " isolated=" << (spu.isolated ? 1 : 0) << '\n';
		out << spu::spu_state_dump(*spu.state, instruction_count);
	}
	if (!any)
	{
		out << "spu: no active thread\n";
	}
	return out.str();
}

const PpuVirtualThread& PpuKernel::thread_at(std::size_t i) const
{
	return threads_.at(i);
}

std::size_t PpuKernel::mutex_count() const
{
	return mutexes_.size();
}

const KernelMutex& PpuKernel::mutex_at(std::size_t i) const
{
	return mutexes_.at(i);
}

std::size_t PpuKernel::cond_count() const
{
	return conds_.size();
}

const KernelCond& PpuKernel::cond_at(std::size_t i) const
{
	return conds_.at(i);
}

std::size_t PpuKernel::sema_count() const
{
	return semaphores_.size();
}

const KernelSem& PpuKernel::sema_at(std::size_t i) const
{
	return semaphores_.at(i);
}

std::size_t PpuKernel::rwlock_count() const
{
	return rwlocks_.size();
}

const KernelRwlock& PpuKernel::rwlock_at(std::size_t i) const
{
	return rwlocks_.at(i);
}

std::size_t PpuKernel::event_queue_count() const
{
	return event_queues_.size();
}

const KernelEventQueue& PpuKernel::event_queue_at(std::size_t i) const
{
	return event_queues_.at(i);
}

s32 PpuKernel::create_event_queue(u64 ipc_key, u32 type, u32 size, u32& id)
{
	if (size == 0 || size > 127 || (type != kEventQueuePpu && type != kEventQueueSpu))
	{
		return kCellEinval;
	}
	if (ipc_key != 0 && find_event_queue_by_key(ipc_key) != 0)
	{
		return kCellEexist;
	}

	KernelEventQueue q;
	q.alive = true;
	q.id = next_sync_id_++;
	q.protocol = kSyncProtocolFifo;
	q.type = type;
	q.size = size;
	q.ipc_key = ipc_key;
	id = q.id;
	event_queues_.push_back(std::move(q));
	return kCellOk;
}

s32 PpuKernel::find_event_queue_by_key(u64 ipc_key) const
{
	if (ipc_key == 0)
	{
		return 0;
	}
	for (const KernelEventQueue& q : event_queues_)
	{
		if (q.alive && q.ipc_key == ipc_key)
		{
			return static_cast<s32>(q.id);
		}
	}
	return 0;
}

bool PpuKernel::post_event(u32 queue_id, const KernelEvent& e)
{
	const s32 i = find_event_queue(queue_id);
	if (i < 0)
	{
		return false;
	}
	return event_queue_post(static_cast<u32>(i), e);
}

std::size_t PpuKernel::event_port_count() const
{
	return event_ports_.size();
}

const KernelEventPort& PpuKernel::event_port_at(std::size_t i) const
{
	return event_ports_.at(i);
}

std::size_t PpuKernel::event_flag_count() const
{
	return event_flags_.size();
}

const KernelEventFlag& PpuKernel::event_flag_at(std::size_t i) const
{
	return event_flags_.at(i);
}

std::size_t PpuKernel::lwmutex_count() const
{
	return lwmutexes_.size();
}

const KernelLwmutex& PpuKernel::lwmutex_at(std::size_t i) const
{
	return lwmutexes_.at(i);
}

std::size_t PpuKernel::lwcond_count() const
{
	return lwconds_.size();
}

const KernelLwcond& PpuKernel::lwcond_at(std::size_t i) const
{
	return lwconds_.at(i);
}

std::size_t PpuKernel::timer_count() const
{
	return timers_.size();
}

const KernelTimer& PpuKernel::timer_at(std::size_t i) const
{
	return timers_.at(i);
}

std::size_t PpuKernel::int_tag_count() const
{
	return int_tags_.size();
}

const KernelIntTag& PpuKernel::int_tag_at(std::size_t i) const
{
	return int_tags_.at(i);
}

std::size_t PpuKernel::int_serv_count() const
{
	return int_servs_.size();
}

const KernelIntServ& PpuKernel::int_serv_at(std::size_t i) const
{
	return int_servs_.at(i);
}

std::size_t PpuKernel::spu_count() const
{
	return spus_.size();
}

const KernelSpu& PpuKernel::spu_at(std::size_t i) const
{
	return spus_.at(i);
}

namespace {

using u16 = std::uint16_t;

constexpr u32 kHleSpursEntry = 0x818u;
constexpr u32 kHleSpursExit = 0x808u;
constexpr u32 kHleSpursSelect = 0x290u;
constexpr u32 kHlePmEntry = 0xa00u;
constexpr u32 kHlePmSyscall = 0xa70u;
constexpr u32 kHleSysWid = 32u;
constexpr u32 kHleTaskTop = 0x3000u;
constexpr u32 kHleTaskSize = 0x3d000u;
constexpr u32 kHleStack = 0x3ffb0u;
constexpr u32 kHleMaxWorkloads = 16u;

u8 ls_u8(KernelSpu& k, u32 ea)
{
	return k.state->ls.read_byte(ea);
}

u16 ls_u16(KernelSpu& k, u32 ea)
{
	return static_cast<u16>((static_cast<u16>(ls_u8(k, ea)) << 8) | ls_u8(k, ea + 1));
}

u32 ls_u32(KernelSpu& k, u32 ea)
{
	return static_cast<u32>(ls_u16(k, ea)) << 16 | ls_u16(k, ea + 2);
}

u64 ls_u64(KernelSpu& k, u32 ea)
{
	return static_cast<u64>(ls_u32(k, ea)) << 32 | ls_u32(k, ea + 4);
}

void ls_set_u8(KernelSpu& k, u32 ea, u8 value)
{
	k.state->ls.write_byte(ea, value);
}

void ls_set_u16(KernelSpu& k, u32 ea, u16 value)
{
	ls_set_u8(k, ea, static_cast<u8>(value >> 8));
	ls_set_u8(k, ea + 1, static_cast<u8>(value));
}

void ls_set_u32(KernelSpu& k, u32 ea, u32 value)
{
	ls_set_u16(k, ea, static_cast<u16>(value >> 16));
	ls_set_u16(k, ea + 2, static_cast<u16>(value));
}

void ls_set_u64(KernelSpu& k, u32 ea, u64 value)
{
	ls_set_u32(k, ea, static_cast<u32>(value >> 32));
	ls_set_u32(k, ea + 4, static_cast<u32>(value));
}

u8 rd8(memory::MemorySpace& mem, u32 ea)
{
	u8 value = 0;
	device::guest_read_u8(mem, ea, value);
	return value;
}

u16 rd16(memory::MemorySpace& mem, u32 ea)
{
	u16 value = 0;
	device::guest_read_be16(mem, ea, value);
	return value;
}

u32 rd32(memory::MemorySpace& mem, u32 ea)
{
	u32 value = 0;
	device::guest_read_be32(mem, ea, value);
	return value;
}

u64 rd64(memory::MemorySpace& mem, u32 ea)
{
	u64 value = 0;
	device::guest_read_be64(mem, ea, value);
	return value;
}

void wr8(memory::MemorySpace& mem, u32 ea, u8 value)
{
	device::guest_write_u8(mem, ea, value);
}

void wr16(memory::MemorySpace& mem, u32 ea, u16 value)
{
	device::guest_write_be16(mem, ea, value);
}

void wr32(memory::MemorySpace& mem, u32 ea, u32 value)
{
	device::guest_write_be32(mem, ea, value);
}

void wr64(memory::MemorySpace& mem, u32 ea, u64 value)
{
	device::guest_write_be64(mem, ea, value);
}

void hle_set_pc(KernelSpu& k, u32 pc)
{
	k.state->pc = pc;
	k.state->npc = pc | (k.state->interrupt_enabled ? 1u : 0u);
}

u32 task_bit(u32 id)
{
	return 0x80000000u >> (id % 32u);
}

u32 bitset_get(const u32 bits[4], u32 id)
{
	return bits[id / 32u] & task_bit(id);
}

void bitset_set(u32 bits[4], u32 id)
{
	bits[id / 32u] |= task_bit(id);
}

void bitset_clear(u32 bits[4], u32 id)
{
	bits[id / 32u] &= ~task_bit(id);
}

void bitset_read(memory::MemorySpace& mem, u32 ea, u32 bits[4])
{
	for (u32 i = 0; i < 4; ++i)
	{
		bits[i] = rd32(mem, ea + i * 4);
	}
}

void bitset_write(memory::MemorySpace& mem, u32 ea, const u32 bits[4])
{
	for (u32 i = 0; i < 4; ++i)
	{
		wr32(mem, ea + i * 4, bits[i]);
	}
}

u32 bitset_count(const u32 bits[4])
{
	u32 count = 0;
	for (u32 i = 0; i < 4; ++i)
	{
		for (u32 bit = 0; bit < 32; ++bit)
		{
			count += (bits[i] >> (31u - bit)) & 1u;
		}
	}
	return count;
}

void update_ready_count(KernelSpu& k, memory::MemorySpace& mem)
{
	u32 ready[4] = {};
	u32 pending[4] = {};
	bitset_read(mem, k.taskset_ea + 0x10, ready);
	bitset_read(mem, k.taskset_ea + 0x20, pending);
	u32 count = 0;
	for (u32 i = 0; i < 4; ++i)
	{
		count += bitset_count(ready) + bitset_count(pending);
	}
	const u32 wid = rd32(mem, k.taskset_ea + 0x74);
	if (wid < kHleMaxWorkloads)
	{
		wr8(mem, k.spurs_ea + wid, static_cast<u8>(std::min(count, 0xffu)));
	}
}

u64 hle_select_workload(KernelSpu& k, memory::MemorySpace& mem, bool is_poll)
{
	u8 contention[kHleMaxWorkloads] = {};
	u8 pending[kHleMaxWorkloads] = {};
	for (u32 i = 0; i < kHleMaxWorkloads; ++i)
	{
		contention[i] = static_cast<u8>(rd8(mem, k.spurs_ea + 0x20 + i) - ls_u8(k, 0x180 + i));
		pending[i] = static_cast<u8>(rd8(mem, k.spurs_ea + 0x30 + i) - ls_u8(k, 0x190 + i));
		if (is_poll && i != ls_u8(k, 0x1dc))
		{
			contention[i] = static_cast<u8>(contention[i] + pending[i]);
		}
	}
	u32 selected = kHleSysWid;
	u32 poll_status = 0;
	const u16 sys_message = rd8(mem, k.spurs_ea + 0x72);
	if ((sys_message & (1u << k.spu_num)) != 0)
	{
		ls_set_u8(k, 0x1eb, 0);
		if (!is_poll || ls_u8(k, 0x1dc) == kHleSysWid)
		{
			wr8(mem, k.spurs_ea + 0x72, static_cast<u8>(sys_message & ~(1u << k.spu_num)));
		}
	}
	else
	{
		u16 max_weight = 0;
		for (u32 i = 0; i < kHleMaxWorkloads; ++i)
		{
			const u16 runnable = ls_u16(k, 0x1ec) & static_cast<u16>(0x8000u >> i);
			const u16 signal = rd16(mem, k.spurs_ea + 0x70) & static_cast<u16>(0x8000u >> i);
			const u8 flag = rd32(mem, k.spurs_ea + 0x60) == 0 && rd8(mem, k.spurs_ea + 0x77) == i ? 1 : 0;
			const u8 ready = std::min<u8>(rd8(mem, k.spurs_ea + i), 8);
			const u8 idle = std::min<u8>(rd8(mem, k.spurs_ea + 0x10 + i), 8);
			const u8 request = static_cast<u8>(ready + idle);
			if (runnable == 0 || ls_u8(k, 0x1a0 + i) == 0 ||
			    rd8(mem, k.spurs_ea + 0x50 + i) <= contention[i])
			{
				continue;
			}
			if (!(flag || signal || (ready != 0 && request > contention[i])))
			{
				continue;
			}
			u16 weight = flag || signal || ready > contention[i] ? 0x8000u : 0;
			weight |= static_cast<u16>((ls_u8(k, 0x1a0 + i) & 0x7fu) << 8);
			weight |= i == ls_u8(k, 0x1dc) ? 0x80u : 0;
			weight |= contention[i] > 0 && rd8(mem, k.spurs_ea + 0x40 + i) > contention[i] ? 0x40u : 0;
			weight |= static_cast<u16>(((8u - contention[i]) & 0x0fu) << 2);
			weight |= ls_u8(k, 0x220 + i) == ls_u8(k, 0x1dc) ? 0x02u : 0;
			weight |= 1u;
			if (weight > max_weight)
			{
				max_weight = weight;
				selected = i;
				poll_status = ready > contention[i] ? 1u : 0;
				poll_status |= signal != 0 ? 2u : 0;
				poll_status |= flag != 0 ? 4u : 0;
			}
		}
		ls_set_u8(k, 0x1eb, selected == kHleSysWid ? 1 : 0);
		if (!is_poll || selected == ls_u8(k, 0x1dc))
		{
			wr16(mem, k.spurs_ea + 0x70, static_cast<u16>(rd16(mem, k.spurs_ea + 0x70) & ~(0x8000u >> selected)));
			if (selected == rd8(mem, k.spurs_ea + 0x77))
			{
				wr32(mem, k.spurs_ea + 0x60, 0xffffffffu);
			}
		}
	}
	if (!is_poll)
	{
		if (selected != kHleSysWid)
		{
			contention[selected] = static_cast<u8>(contention[selected] + 1);
		}
		for (u32 i = 0; i < kHleMaxWorkloads; ++i)
		{
			wr8(mem, k.spurs_ea + 0x20 + i, contention[i]);
			wr8(mem, k.spurs_ea + 0x30 + i, static_cast<u8>(rd8(mem, k.spurs_ea + 0x30 + i) - ls_u8(k, 0x190 + i)));
			ls_set_u8(k, 0x180 + i, 0);
			ls_set_u8(k, 0x190 + i, 0);
		}
		if (selected != kHleSysWid)
		{
			ls_set_u8(k, 0x180 + selected, 1);
		}
		ls_set_u8(k, 0x1dc, static_cast<u8>(selected));
	}
	else if (selected != ls_u8(k, 0x1dc))
	{
		if (selected != kHleSysWid)
		{
			pending[selected] = static_cast<u8>(pending[selected] + 1);
		}
		for (u32 i = 0; i < kHleMaxWorkloads; ++i)
		{
			wr8(mem, k.spurs_ea + 0x30 + i, pending[i]);
			ls_set_u8(k, 0x190 + i, 0);
		}
		if (selected != kHleSysWid)
		{
			ls_set_u8(k, 0x190 + selected, 1);
		}
	}
	else
	{
		for (u32 i = 0; i < kHleMaxWorkloads; ++i)
		{
			wr8(mem, k.spurs_ea + 0x30 + i, static_cast<u8>(rd8(mem, k.spurs_ea + 0x30 + i) - ls_u8(k, 0x190 + i)));
			ls_set_u8(k, 0x190 + i, 0);
		}
	}
	if (mem.valid(k.spurs_ea, 0x80))
	{
		std::memcpy(k.state->ls.data.data() + 0x100, mem.cptr(k.spurs_ea), 0x80);
	}
	return static_cast<u64>(selected) << 32 | poll_status;
}

void hle_dispatch_workload(KernelSpu& k, memory::MemorySpace& mem, u64 selected)
{
	const u32 wid = static_cast<u32>(selected >> 32);
	const u32 poll_status = static_cast<u32>(selected);
	u32 info_ea = k.spurs_ea + 0xd00;
	if (wid < kHleMaxWorkloads)
	{
		info_ea = k.spurs_ea + 0xb00 + wid * 0x20;
	}
	const u64 addr = rd64(mem, info_ea);
	const u64 arg = rd64(mem, info_ea + 8);
	const u32 size = rd32(mem, info_ea + 0x10);
	const u8 unique = rd8(mem, info_ea + 0x14);
	u8* const ls = k.state->ls.data.data();
	if (mem.valid(info_ea, 0x20))
	{
		std::memcpy(ls + 0x3ffe0, mem.cptr(info_ea), 0x20);
	}
	if (ls_u64(k, 0x1d0) != addr)
	{
		if (addr != 0x100 && addr != 0x200 && mem.valid(static_cast<u32>(addr), size))
		{
			std::memcpy(ls + kHlePmEntry, mem.cptr(static_cast<u32>(addr)), size);
		}
		ls_set_u64(k, 0x1d0, addr);
		ls_set_u8(k, 0x1d8, unique);
	}
	ls_set_u8(k, 0x1e8, 0);
	ls_set_u8(k, 0x1e9, 0);
	k.state->r[0].set_u32(3, ls_u32(k, 0x1e0));
	k.state->r[1].set_u32(3, kHleStack);
	k.state->r[3].set_u32(3, 0x100);
	k.state->r[4].clear();
	k.state->r[4].set_u64(1, arg);
	k.state->r[5].set_u32(3, poll_status);
	hle_set_pc(k, kHlePmEntry);
}

void hle_activate_workload(KernelSpu& k, memory::MemorySpace& mem)
{
	for (u32 i = 0; i < 0x200; ++i)
	{
		ls_set_u8(k, 0x30000 + i, rd8(mem, k.spurs_ea + 0xb00 + i));
	}
	u16 runnable = 0;
	for (u32 i = 0; i < kHleMaxWorkloads; ++i)
	{
		const u8 priority = ls_u8(k, 0x30018 + i * 0x20 + k.spu_num);
		ls_set_u8(k, 0x1a0 + i, static_cast<u8>(priority == 0 ? 0 : 0x10 - priority));
		ls_set_u8(k, 0x220 + i, ls_u8(k, 0x30014 + i * 0x20));
		const u8 state = rd8(mem, k.spurs_ea + 0x80 + i);
		u8 status = rd8(mem, k.spurs_ea + 0x90 + i);
		if (state == 2)
		{
			status |= static_cast<u8>(1u << k.spu_num);
			runnable |= static_cast<u16>(0x8000u >> i);
		}
		else
		{
			status &= static_cast<u8>(~(1u << k.spu_num));
		}
		wr8(mem, k.spurs_ea + 0x90 + i, status);
	}
	ls_set_u16(k, 0x1ec, runnable);
	ls_set_u16(k, 0x1ee, 0);
	for (u32 i = 0; i < 0x80; ++i)
	{
		ls_set_u8(k, 0x2d80 + i, rd8(mem, k.spurs_ea + 0x80 + i));
	}
}

void hle_system_service(KernelSpu& k, memory::MemorySpace& mem)
{
	if (ls_u8(k, 0x1ea) == 0)
	{
		ls_set_u8(k, 0x1ea, 1);
		wr8(mem, k.spurs_ea + 0xc8, static_cast<u8>(rd8(mem, k.spurs_ea + 0xc8) | (1u << k.spu_num)));
		for (u32 i = 0; i < 0x80; ++i)
		{
			ls_set_u8(k, 0x2d80 + i, rd8(mem, k.spurs_ea + 0x80 + i));
		}
	}
	hle_activate_workload(k, mem);
	const u64 selected = hle_select_workload(k, mem, true);
	if (static_cast<u32>(selected >> 32) == kHleSysWid)
	{
		k.state->r[3].set_u32(3, 0);
		hle_set_pc(k, ls_u32(k, 0x1e0));
	}
	else
	{
		hle_set_pc(k, ls_u32(k, 0x1e0));
	}
}

u32 hle_select_task(KernelSpu& k, memory::MemorySpace& mem, u32& is_waiting)
{
	u32 running[4] = {};
	u32 ready[4] = {};
	u32 pending[4] = {};
	u32 signalled[4] = {};
	u32 waiting[4] = {};
	u32 enabled[4] = {};
	bitset_read(mem, k.taskset_ea + 0x00, running);
	bitset_read(mem, k.taskset_ea + 0x10, ready);
	bitset_read(mem, k.taskset_ea + 0x20, pending);
	bitset_read(mem, k.taskset_ea + 0x30, enabled);
	bitset_read(mem, k.taskset_ea + 0x40, signalled);
	bitset_read(mem, k.taskset_ea + 0x50, waiting);
	u32 available[4];
	for (u32 i = 0; i < 4; ++i)
	{
		available[i] = (ready[i] | pending[i] | signalled[i]) & enabled[i] & ~running[i];
	}
	const u8 flag_wait = rd8(mem, k.taskset_ea + 0x72);
	if (flag_wait < 128)
	{
		bitset_clear(available, flag_wait);
	}
	const u8 last = rd8(mem, k.taskset_ea + 0x73);
	u32 selected = 128;
	for (u32 i = 1; i <= 128 && selected == 128; ++i)
	{
		const u32 candidate = (last + i) % 128;
		if (bitset_get(available, candidate))
		{
			selected = candidate;
		}
	}
	if (selected == 128)
	{
		is_waiting = bitset_get(waiting, 127) != 0 ? 1 : 0;
		return selected;
	}
	is_waiting = bitset_get(waiting, selected) != 0 ? 1 : 0;
	bitset_set(running, selected);
	bitset_clear(waiting, selected);
	bitset_clear(pending, selected);
	bitset_clear(signalled, selected);
	bitset_write(mem, k.taskset_ea + 0x00, running);
	bitset_write(mem, k.taskset_ea + 0x20, pending);
	bitset_write(mem, k.taskset_ea + 0x40, signalled);
	bitset_write(mem, k.taskset_ea + 0x50, waiting);
	wr8(mem, k.taskset_ea + 0x73, static_cast<u8>(selected));
	return selected;
}

void save_task_context(KernelSpu& k)
{
	u8* const ls = k.state->ls.data.data();
	for (u32 i = 0; i < 128; ++i)
	{
		std::memcpy(k.hle_saved_regs[i].data(), &k.state->r[i], 16);
	}
	std::memcpy(k.hle_saved_ls.data(), ls + kHleTaskTop, kHleTaskSize);
	k.hle_saved_task = k.hle_current_task;
}

void restore_task_context(KernelSpu& k)
{
	u8* const ls = k.state->ls.data.data();
	for (u32 i = 0; i < 128; ++i)
	{
		std::memcpy(&k.state->r[i], k.hle_saved_regs[i].data(), 16);
	}
	std::memcpy(ls + kHleTaskTop, k.hle_saved_ls.data(), kHleTaskSize);
}

bool load_task_elf(KernelSpu& k, memory::MemorySpace& mem, u64 elf_ea)
{
	if (elf_ea == 0 || elf_ea > 0xffffffffull || !mem.valid(static_cast<u32>(elf_ea), 52))
	{
		return false;
	}
	const auto be16 = [](const u8* p) {
		return static_cast<u16>((static_cast<u16>(p[0]) << 8) | p[1]);
	};
	const auto be32 = [](const u8* p) {
		return static_cast<u32>(p[0]) << 24 | static_cast<u32>(p[1]) << 16 |
		       static_cast<u32>(p[2]) << 8 | p[3];
	};
	const u8* const header = mem.cptr(static_cast<u32>(elf_ea));
	const u32 phoff = be32(header + 28);
	const u16 phnum = be16(header + 44);
	const u16 phentsize = be16(header + 42);
	u64 image_size = static_cast<u64>(phoff) + static_cast<u64>(phnum) * phentsize;
	for (u32 i = 0; i < phnum; ++i)
	{
		const u8* const ph = mem.cptr(static_cast<u32>(elf_ea) + phoff + i * phentsize);
		if (be32(ph) == 1)
		{
			image_size = std::max(image_size, static_cast<u64>(be32(ph + 4)) + be32(ph + 16));
		}
	}
	if (image_size > 0x100000 || !mem.valid(static_cast<u32>(elf_ea), static_cast<u32>(image_size)))
	{
		return false;
	}
	std::vector<u8> image(static_cast<std::size_t>(image_size));
	std::memcpy(image.data(), mem.cptr(static_cast<u32>(elf_ea)), image.size());
	std::memset(k.state->ls.data.data() + kHleTaskTop, 0, kHleTaskSize);
	const spu::SpuLoadResult loaded = spu::spu_load_elf(*k.state, image.data(), image.size());
	return loaded.ok;
}

void hle_dispatch_task(KernelSpu& k, memory::MemorySpace& mem)
{
	u32 is_waiting = 0;
	const u32 task_id = hle_select_task(k, mem, is_waiting);
	(void)is_waiting;
	if (task_id >= 128)
	{
		k.hle_current_task = 0xff;
		k.hle_task_active = false;
		hle_set_pc(k, ls_u32(k, 0x1e0));
		return;
	}
	const u32 info_ea = k.taskset_ea + 0x80 + task_id * 48;
	const u64 elf_ea = rd64(mem, info_ea + 0x10);
	u8* const ls = k.state->ls.data.data();
	if (k.hle_task_active && k.hle_saved_task == task_id)
	{
		restore_task_context(k);
		k.hle_return_pc = k.state->r[0].u32(3);
		k.state->r[3].clear();
		hle_set_pc(k, k.hle_return_pc);
	}
	else
	{
		if (!load_task_elf(k, mem, elf_ea))
		{
			k.hle_current_task = task_id;
			hle_set_pc(k, ls_u32(k, 0x1e0));
			return;
		}
		k.state->r[0].set_u32(3, ls_u32(k, 0x1e0));
		k.state->r[1].set_u32(3, 0x3fd90);
		k.state->r[2].clear();
		for (u32 word = 0; word < 4; ++word)
		{
			k.state->r[3].set_u32(word, ls_u32(k, 0x2780 + word * 4));
		}
		k.state->r[4].clear();
		k.state->r[4].set_u64(0, rd64(mem, k.taskset_ea + 0x60));
		k.state->r[4].set_u64(1, rd64(mem, k.taskset_ea + 0x68));
		for (u32 reg = 5; reg < 128; ++reg)
		{
			k.state->r[reg].clear();
		}
		ls[0x2840] = 'T';
		ls[0x2841] = 'K';
		ls[0x2842] = 'S';
		ls[0x2843] = 'T';
	}
	if (mem.valid(k.taskset_ea, 0x80))
	{
		std::memcpy(ls + 0x2700, mem.cptr(k.taskset_ea), 0x80);
	}
	if (mem.valid(info_ea, 48))
	{
		std::memcpy(ls + 0x2780, mem.cptr(info_ea), 48);
	}
	ls_set_u32(k, 0x27c0, 0x100);
	ls_set_u32(k, 0x27c4, kHlePmSyscall);
	ls_set_u32(k, 0x27cc, k.spu_num);
	ls_set_u32(k, 0x27d0, 31);
	ls_set_u32(k, 0x27d4, task_id);
	k.hle_current_task = task_id;
	k.hle_task_active = true;
	update_ready_count(k, mem);
}

void hle_taskset_entry(KernelSpu& k, memory::MemorySpace& mem)
{
	k.taskset_ea = static_cast<u32>(k.state->r[4].u64(1));
	ls_set_u64(k, 0x27b8, k.taskset_ea);
	ls_set_u32(k, 0x27c0, 0x100);
	ls_set_u32(k, 0x27c4, kHlePmSyscall);
	ls_set_u32(k, 0x27cc, k.spu_num);
	ls_set_u32(k, 0x27d0, 31);
	ls_set_u32(k, 0x27d4, 0xffffffffu);
	ls_set_u8(k, 0x1e8, 'T');
	ls_set_u8(k, 0x1e9, 'K');
	hle_dispatch_task(k, mem);
}

bool hle_task_ready(KernelSpu& k, memory::MemorySpace& mem)
{
	u32 running[4] = {};
	u32 ready[4] = {};
	u32 pending[4] = {};
	u32 signalled[4] = {};
	u32 enabled[4] = {};
	bitset_read(mem, k.taskset_ea + 0x00, running);
	bitset_read(mem, k.taskset_ea + 0x10, ready);
	bitset_read(mem, k.taskset_ea + 0x20, pending);
	bitset_read(mem, k.taskset_ea + 0x30, enabled);
	bitset_read(mem, k.taskset_ea + 0x40, signalled);
	for (u32 i = 0; i < 4; ++i)
	{
		const u32 available = (ready[i] | pending[i] | signalled[i]) & enabled[i] & ~running[i];
		if (available != 0)
		{
			return true;
		}
	}
	return false;
}

void hle_taskset_syscall(KernelSpu& k, memory::MemorySpace& mem)
{
	const u32 syscall_num = k.state->r[3].u32(3) & 0x0fu;
	const u32 return_pc = k.state->r[0].u32(3);
	u32 running[4] = {};
	u32 ready[4] = {};
	u32 pending[4] = {};
	u32 signalled[4] = {};
	u32 waiting[4] = {};
	u32 enabled[4] = {};
	bitset_read(mem, k.taskset_ea + 0x00, running);
	bitset_read(mem, k.taskset_ea + 0x10, ready);
	bitset_read(mem, k.taskset_ea + 0x20, pending);
	bitset_read(mem, k.taskset_ea + 0x40, signalled);
	bitset_read(mem, k.taskset_ea + 0x50, waiting);
	bitset_read(mem, k.taskset_ea + 0x30, enabled);
	bool deschedule = false;
	u32 rc = 0;
	switch (syscall_num)
	{
	case 0:
		if (k.hle_current_task < 128)
		{
			bitset_clear(running, k.hle_current_task);
			bitset_clear(enabled, k.hle_current_task);
			bitset_clear(signalled, k.hle_current_task);
			bitset_clear(ready, k.hle_current_task);
			bitset_clear(pending, k.hle_current_task);
			bitset_clear(waiting, k.hle_current_task);
		}
		bitset_write(mem, k.taskset_ea + 0x00, running);
		bitset_write(mem, k.taskset_ea + 0x10, ready);
		bitset_write(mem, k.taskset_ea + 0x20, pending);
		bitset_write(mem, k.taskset_ea + 0x30, enabled);
		bitset_write(mem, k.taskset_ea + 0x40, signalled);
		bitset_write(mem, k.taskset_ea + 0x50, waiting);
		k.hle_saved_task = 0xff;
		k.hle_task_active = false;
		deschedule = true;
		break;
	case 1:
		if (hle_task_ready(k, mem))
		{
			save_task_context(k);
			bitset_clear(running, k.hle_current_task);
			bitset_set(waiting, k.hle_current_task);
			deschedule = true;
		}
		break;
	case 2:
		if (bitset_get(signalled, k.hle_current_task) == 0)
		{
			save_task_context(k);
			bitset_clear(running, k.hle_current_task);
			bitset_set(waiting, k.hle_current_task);
			bitset_clear(signalled, k.hle_current_task);
			bitset_clear(ready, k.hle_current_task);
			deschedule = true;
		}
		break;
	case 3:
		rc = hle_task_ready(k, mem) ? 2u : 0u;
		if (static_cast<u32>(hle_select_workload(k, mem, true) >> 32) != ls_u8(k, 0x1dc))
		{
			rc |= 4u;
		}
		break;
	case 4:
	{
		const u8 flag_wait = rd8(mem, k.taskset_ea + 0x72);
		if (flag_wait < 128)
		{
			wr8(mem, k.taskset_ea + 0x72, 0x80);
			rc = 1;
		}
		else
		{
			wr8(mem, k.taskset_ea + 0x72, 0x81);
			save_task_context(k);
			bitset_clear(running, k.hle_current_task);
			bitset_set(waiting, k.hle_current_task);
			deschedule = true;
		}
		break;
	}
	default:
		rc = 0x80010025u;
		break;
	}
	bitset_write(mem, k.taskset_ea + 0x00, running);
	bitset_write(mem, k.taskset_ea + 0x10, ready);
	bitset_write(mem, k.taskset_ea + 0x20, pending);
	bitset_write(mem, k.taskset_ea + 0x40, signalled);
	bitset_write(mem, k.taskset_ea + 0x50, waiting);
	if (deschedule)
	{
		update_ready_count(k, mem);
		hle_dispatch_task(k, mem);
	}
	else
	{
		k.state->r[3].set_u32(3, rc);
		hle_set_pc(k, return_pc);
	}
}

void hle_workload_exit(KernelSpu& k, memory::MemorySpace& mem)
{
	if (k.taskset_ea != 0 && k.hle_task_active && k.hle_current_task < 128)
	{
		u32 running[4] = {};
		u32 ready[4] = {};
		u32 pending[4] = {};
		u32 signalled[4] = {};
		u32 waiting[4] = {};
		u32 enabled[4] = {};
		bitset_read(mem, k.taskset_ea + 0x00, running);
		bitset_read(mem, k.taskset_ea + 0x10, ready);
		bitset_read(mem, k.taskset_ea + 0x20, pending);
		bitset_read(mem, k.taskset_ea + 0x40, signalled);
		bitset_read(mem, k.taskset_ea + 0x50, waiting);
		bitset_read(mem, k.taskset_ea + 0x30, enabled);
		bitset_clear(running, k.hle_current_task);
		bitset_clear(enabled, k.hle_current_task);
		bitset_clear(signalled, k.hle_current_task);
		bitset_clear(ready, k.hle_current_task);
		bitset_clear(pending, k.hle_current_task);
		bitset_clear(waiting, k.hle_current_task);
		bitset_write(mem, k.taskset_ea + 0x00, running);
		bitset_write(mem, k.taskset_ea + 0x10, ready);
		bitset_write(mem, k.taskset_ea + 0x20, pending);
		bitset_write(mem, k.taskset_ea + 0x30, enabled);
		bitset_write(mem, k.taskset_ea + 0x40, signalled);
		bitset_write(mem, k.taskset_ea + 0x50, waiting);
		k.hle_saved_task = 0xff;
		k.hle_task_active = false;
	}
	k.state->r[3].clear();
	const u64 selected = hle_select_workload(k, mem, false);
	hle_dispatch_workload(k, mem, selected);
}

void hle_pm_entry(KernelSpu& k, memory::MemorySpace& mem)
{
	if (ls_u8(k, 0x1dc) == kHleSysWid)
	{
		hle_system_service(k, mem);
	}
	else
	{
		hle_taskset_entry(k, mem);
	}
}

void hle_kernel_entry(KernelSpu& k, memory::MemorySpace& mem)
{
	std::memset(k.state->ls.data.data() + 0x100, 0, 0x190);
	ls_set_u64(k, 0x1c0, static_cast<u64>(k.spurs_ea));
	ls_set_u32(k, 0x1c8, k.spu_num);
	ls_set_u32(k, 0x1cc, 31);
	ls_set_u32(k, 0x1d8, 0x20);
	ls_set_u32(k, 0x1dc, kHleSysWid);
	ls_set_u32(k, 0x1e0, kHleSpursExit);
	ls_set_u32(k, 0x1e4, kHleSpursSelect);
	ls_set_u32(k, 0x1f0, 0xf0020000u);
	ls_set_u32(k, 0x200, 0x20000u);
	ls_set_u32(k, 0x280, 0x423a3a02u);
	ls_set_u32(k, 0x284, 0x43f43a82u);
	ls_set_u32(k, 0x288, 0x43f26502u);
	ls_set_u32(k, 0x28c, 0x420eb382u);
	hle_dispatch_workload(k, mem, static_cast<u64>(kHleSysWid) << 32);
}

}


bool PpuKernel::start_spurs_hle(memory::MemorySpace& mem, u32 spurs_ea, u32 spu_num)
{
	const u64 launch_key = (static_cast<u64>(spurs_ea) << 32) | (0x80000000u | spu_num);
	if (std::find(launched_spu_elfs_.begin(), launched_spu_elfs_.end(), launch_key) !=
	    launched_spu_elfs_.end())
	{
		return true;
	}
	u32 slot = kRawSpuSlotCount;
	for (u32 candidate = 0; candidate < kRawSpuSlotCount; ++candidate)
	{
		bool used = false;
		for (const KernelSpu& spu : spus_)
		{
			if (spu.alive && !spu.isolated && spu.id == candidate)
			{
				used = true;
				break;
			}
		}
		if (!used)
		{
			slot = candidate;
			break;
		}
	}
	if (slot == kRawSpuSlotCount)
	{
		return false;
	}
	KernelSpu spu;
	spu.id = slot;
	spu.alive = true;
	spu.spurs_hle = true;
	spu.spurs_ea = spurs_ea;
	spu.spu_num = spu_num;
	spu.state = std::make_unique<spu::SpuState>();
	spu.state->attach_memory(&mem);
	spu.state->reset_dec(guest_time_ns_);
	spu.regs = std::make_unique<spu::SpuControlRegisters>(*spu.state, slot);
	spu.mmio_mem = &mem;
	mem.attach_mmio(slot, spu.regs.get());
	mem.attach_local_store(slot, spu.state->ls.data.data());
	spu.state->pc = kHleSpursEntry;
	spu.state->npc = kHleSpursEntry;
	spu.state->r[3].set_u32(3, spu_num);
	spu.state->r[4].set_u64(1, spurs_ea);
	if (!spu::spu_try_start(*spu.state))
	{
		release_spu(spu);
		return false;
	}
	spus_.push_back(std::move(spu));
	launched_spu_elfs_.push_back(launch_key);
	return true;
}

bool PpuKernel::handle_spurs_hle(KernelSpu& spu, u64& steps)
{
	if (!spu.spurs_hle || spu.state == nullptr || spu.mmio_mem == nullptr)
	{
		return false;
	}
	memory::MemorySpace& mem = *spu.mmio_mem;
	const u32 pc = spu.state->pc & ~3u;
	switch (pc)
	{
	case kHleSpursEntry:
		hle_kernel_entry(spu, mem);
		steps = 1;
		return true;
	case kHleSpursExit:
		hle_workload_exit(spu, mem);
		steps = 1;
		return true;
	case kHleSpursSelect:
	{
		const bool is_poll = spu.state->r[3].u32(3) != 0;
		const u64 selected = hle_select_workload(spu, mem, is_poll);
		spu.state->r[3].set_u64(1, selected);
		hle_set_pc(spu, pc + 4);
		steps = 1;
		return true;
	}
	case kHlePmEntry:
		hle_pm_entry(spu, mem);
		steps = 1;
		return true;
	case kHlePmSyscall:
		hle_taskset_syscall(spu, mem);
		steps = 1;
		return true;
	default:
		return false;
	}
}

bool PpuKernel::load_and_start_spu_elf(memory::MemorySpace& mem, u32 elf_ea, u32 arg_ea,
                                       u32 spu_num)
{
	const u64 launch_key = (static_cast<u64>(elf_ea) << 32) | spu_num;
	if (std::find(launched_spu_elfs_.begin(), launched_spu_elfs_.end(), launch_key) !=
	    launched_spu_elfs_.end())
	{
		return true;
	}
	if (!mem.valid(elf_ea, 52))
	{
		return false;
	}
	const u8* const header = mem.cptr(elf_ea);
	const auto be16 = [](const u8* p) {
		return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
		                                  static_cast<std::uint16_t>(p[1]));
	};
	const auto be32 = [](const u8* p) {
		return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
		       (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
	};
	if (header[0] != 0x7f || header[1] != 'E' || header[2] != 'L' || header[3] != 'F' ||
	    header[4] != 1 || header[5] != 2 || be16(header + 16) != 2 || be16(header + 18) != 23 ||
	    be16(header + 40) != 52 || be16(header + 42) != 32)
	{
		return false;
	}
	const u32 phoff = be32(header + 28);
	const std::uint16_t phnum = be16(header + 44);
	if (phnum == 0 || phnum > 16)
	{
		return false;
	}
	const u64 table_end = static_cast<u64>(phoff) + static_cast<u64>(phnum) * 32;
	if (table_end > 0x100000 || !mem.valid(elf_ea, static_cast<u32>(table_end)))
	{
		return false;
	}
	u32 image_size = static_cast<u32>(table_end);
	for (std::uint16_t i = 0; i < phnum; ++i)
	{
		const u8* const ph = mem.cptr(elf_ea + phoff + static_cast<u32>(i) * 32);
		if (be32(ph) != 1)
		{
			continue;
		}
		const u64 end = static_cast<u64>(be32(ph + 4)) + static_cast<u64>(be32(ph + 16));
		if (end > 0x100000)
		{
			return false;
		}
		image_size = std::max(image_size, static_cast<u32>(end));
	}
	if (!mem.valid(elf_ea, image_size))
	{
		return false;
	}
	std::vector<u8> image(image_size);
	std::memcpy(image.data(), mem.cptr(elf_ea), image.size());

	u32 slot = kRawSpuSlotCount;
	for (u32 candidate = 0; candidate < kRawSpuSlotCount; ++candidate)
	{
		bool used = false;
		for (const KernelSpu& spu : spus_)
		{
			if (spu.alive && !spu.isolated && spu.id == candidate)
			{
				used = true;
				break;
			}
		}
		if (!used)
		{
			slot = candidate;
			break;
		}
	}
	if (slot == kRawSpuSlotCount)
	{
		return false;
	}
	KernelSpu spu;
	spu.id = slot;
	spu.alive = true;
	spu.state = std::make_unique<spu::SpuState>();
	spu.state->attach_memory(&mem);
	spu.state->reset_dec(guest_time_ns_);
	spu.regs = std::make_unique<spu::SpuControlRegisters>(*spu.state, slot);
	spu.mmio_mem = &mem;
	mem.attach_mmio(slot, spu.regs.get());
	mem.attach_local_store(slot, spu.state->ls.data.data());
	const spu::SpuLoadResult loaded = spu::spu_load_elf(*spu.state, image.data(), image.size());
	if (!loaded.ok)
	{
		release_spu(spu);
		return false;
	}
	spu.state->r[0].set_u32(3, 0);
	spu.state->r[1].set_u32(3, 0x3ffb0);
	spu.state->r[3].set_u32(3, spu_num);
	spu.state->r[4].set_u32(2, static_cast<u32>(static_cast<u64>(arg_ea) >> 32));
	spu.state->r[4].set_u32(3, arg_ea);
	spu.state->r[5].set_u32(3, 0);
	if (!spu::spu_try_start(*spu.state))
	{
		release_spu(spu);
		return false;
	}
	spus_.push_back(std::move(spu));
	launched_spu_elfs_.push_back(launch_key);
	return true;
}

bool PpuKernel::spu_limits_set() const
{
	return spu_initialized_;
}

u32 PpuKernel::spu_max_raw() const
{
	return spu_max_raw_;
}

std::size_t PpuKernel::mem_alloc_count() const
{
	return mem_allocs_.size();
}

const KernelMemAlloc& PpuKernel::mem_alloc_at(std::size_t i) const
{
	return mem_allocs_.at(i);
}

std::size_t PpuKernel::mem_container_count() const
{
	return mem_containers_.size();
}

const KernelMemContainer& PpuKernel::mem_container_at(std::size_t i) const
{
	return mem_containers_.at(i);
}

u64 PpuKernel::mem_default_used() const
{
	return mem_default_used_;
}

u32 PpuKernel::alloc_user_memory(u64 size, u32 align)
{
	return alloc_mem(size, align, 0);
}

bool PpuKernel::free_user_memory(u32 addr)
{
	return release_mem(addr);
}

std::size_t PpuKernel::mmap_area_count() const
{
	std::size_t n = 0;
	for (const KernelMmapArea& a : mmap_areas_)
	{
		if (a.alive)
		{
			n++;
		}
	}
	return n;
}

const KernelMmapArea& PpuKernel::mmap_area_at(std::size_t i) const
{
	return mmap_areas_.at(i);
}

std::size_t PpuKernel::mmap_shm_count() const
{
	std::size_t n = 0;
	for (const KernelMmapShm& m : mmap_shms_)
	{
		if (m.alive)
		{
			n++;
		}
	}
	return n;
}

const KernelMmapShm& PpuKernel::mmap_shm_at(std::size_t i) const
{
	return mmap_shms_.at(i);
}

std::size_t PpuKernel::mmap_pf_count() const
{
	return mmap_pf_.size();
}

const KernelMmapPf& PpuKernel::mmap_pf_at(std::size_t i) const
{
	return mmap_pf_.at(i);
}

std::size_t PpuKernel::fs_file_count() const
{
	std::size_t n = 0;
	for (const KernelFsFile& f : fs_files_)
	{
		if (f.alive)
		{
			n++;
		}
	}
	return n;
}

std::size_t PpuKernel::fs_open_fd_count() const
{
	std::size_t n = 0;
	for (const KernelFsFd& f : fs_fds_)
	{
		if (f.open)
		{
			n++;
		}
	}
	return n;
}

std::size_t PpuKernel::fs_dir_count() const
{
	std::size_t n = 0;
	for (const KernelFsFd& f : fs_fds_)
	{
		if (f.open && f.is_dir)
		{
			n++;
		}
	}
	return n;
}

std::size_t PpuKernel::fs_dir_path_count() const
{
	return fs_dir_paths_.size();
}

u64 PpuKernel::guest_time() const
{
	return guest_time_ns_;
}

void PpuKernel::set_step_time(u64 ns)
{
	step_time_ns_ = ns;
}

u64 PpuKernel::step_time() const
{
	return step_time_ns_;
}

const KernelPerformanceCounters& PpuKernel::performance_counters() const
{
	return performance_;
}

void PpuKernel::set_clock(NowFn fn)
{
	clock_ = fn ? fn : host_clock;
}

NowFn PpuKernel::clock() const
{
	return clock_;
}

void PpuKernel::set_console(std::ostream* out)
{
	console_ = out;
}

std::ostream* PpuKernel::console() const
{
	return console_;
}

void PpuKernel::set_process_tls(u32 seg_size, u32 mem_size)
{
	tls_seg_size_ = seg_size;
	tls_mem_size_ = std::max(mem_size, seg_size);
}

u64 PpuKernel::system_time_us() const
{
	u64 sec = 0;
	u64 nsec = 0;
	clock_(sec, nsec);
	return sec * 1'000'000ull + nsec / 1'000ull;
}

u32 PpuKernel::initialize_process_tls(ppu::PpuState& s, u32 seg_ea, u32 seg_size, u32 mem_size)
{
	// RPCS3's sys_initialize_tls returns early when r13 is already live, so a
	// second call from the same thread is a quiet success rather than EAGAIN.
	if (s.gpr[13] != 0)
	{
		return kCellOk;
	}
	if (mem_size < seg_size)
	{
		return kCellEinval;
	}
	if (seg_size != 0 && (seg_ea == 0 || !s.mem.valid(seg_ea, seg_size)))
	{
		return kCellEfault;
	}
	if (threads_.empty() || current_ >= threads_.size())
	{
		return kCellEinval;
	}

	PpuVirtualThread& t = threads_[current_];
	if (t.tls_ea != 0)
	{
		return kCellOk;
	}

	// Static TLS is addressed at negative offsets from r13. Keep the customary
	// 0x7000-byte window, but grow it when the image itself is larger so the
	// thread pointer still sits at the end of the image instead of inside it.
	const u32 image_span = std::max(mem_size, kTlsStaticWindow);
	const u32 tp_offset = kTlsSysAreaSize + image_span;
	const u32 block_size = (tp_offset + 15u) & ~15u;
	const u32 block = alloc_mem(block_size, 16, 0);
	if (block == 0)
	{
		return kCellEnomem;
	}

	u8* p = s.mem.ptr(block);
	std::memset(p, 0, block_size);
	if (seg_size != 0)
	{
		std::memcpy(p + kTlsSysAreaSize, s.mem.ptr(seg_ea), seg_size);
	}

	t.tls_ea = block;
	t.tls_size = block_size;
	t.tls_external = false;
	tls_seg_ea_ = seg_size != 0 ? seg_ea : 0;
	tls_seg_size_ = seg_size;
	tls_mem_size_ = mem_size;

	s.gpr[13] = static_cast<u64>(block) + tp_offset;
	return kCellOk;
}

u32 PpuKernel::cell_fs_open_prx(ppu::PpuState& s, u32 path_ea, s32 flags,
                                u32 fd_ea, u32 arg_ea, u64 size)
{
	// cellFsOpen(path, flags, fd*, arg, size) derives the mode that sys_fs_open
	// takes as its fourth argument, then shifts arg/size to r7/r8.
	const u32 mode = (flags & kFsOCreat) != 0
	                     ? static_cast<u32>(kFsSIrusr | kFsSIwusr)
	                     : 0;
	s.gpr[3] = path_ea;
	s.gpr[4] = static_cast<u32>(flags);
	s.gpr[5] = fd_ea;
	s.gpr[6] = mode;
	s.gpr[7] = arg_ea;
	s.gpr[8] = size;
	(void)handle_fs_open(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_read_prx(ppu::PpuState& s, u32 fd, u32 buf_ea, u64 nbytes,
                                u32 nread_ea)
{
	s.gpr[3] = fd;
	s.gpr[4] = buf_ea;
	s.gpr[5] = nbytes;
	s.gpr[6] = nread_ea;
	(void)handle_fs_read(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_write_prx(ppu::PpuState& s, u32 fd, u32 buf_ea, u64 nbytes,
                                 u32 nwrite_ea)
{
	s.gpr[3] = fd;
	s.gpr[4] = buf_ea;
	s.gpr[5] = nbytes;
	s.gpr[6] = nwrite_ea;
	(void)handle_fs_write(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_close_prx(ppu::PpuState& s, u32 fd)
{
	s.gpr[3] = fd;
	(void)handle_fs_close(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_lseek_prx(ppu::PpuState& s, u32 fd, s64 offset, u32 whence,
                                 u32 pos_ea)
{
	s.gpr[3] = fd;
	s.gpr[4] = static_cast<u64>(offset);
	s.gpr[5] = whence;
	s.gpr[6] = pos_ea;
	(void)handle_fs_lseek(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_fstat_prx(ppu::PpuState& s, u32 fd, u32 stat_ea)
{
	s.gpr[3] = fd;
	s.gpr[4] = stat_ea;
	(void)handle_fs_fstat(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_stat_prx(ppu::PpuState& s, u32 path_ea, u32 stat_ea)
{
	s.gpr[3] = path_ea;
	s.gpr[4] = stat_ea;
	(void)handle_fs_stat(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_mkdir_prx(ppu::PpuState& s, u32 path_ea, u32 mode)
{
	s.gpr[3] = path_ea;
	s.gpr[4] = mode;
	(void)handle_fs_mkdir(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_fsync_prx(ppu::PpuState& s, u32 fd)
{
	s.gpr[3] = fd;
	(void)handle_fs_fsync(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::cell_fs_ftruncate_prx(ppu::PpuState& s, u32 fd, u64 size)
{
	s.gpr[3] = fd;
	s.gpr[4] = size;
	(void)handle_fs_ftruncate(s);
	return static_cast<u32>(s.gpr[3]);
}

u32 PpuKernel::process_atexitspawn_prx(u64 func)
{
	// RPCS3 stores the first function in g_ppu_atexitspawn and ignores later
	// registrations; the export itself returns void.
	if (process_atexitspawn_ == 0)
	{
		process_atexitspawn_ = func;
	}
	return kCellOk;
}

u32 PpuKernel::process_at_exitspawn_prx(u64 func)
{
	if (process_at_exitspawn_ == 0)
	{
		process_at_exitspawn_ = func;
	}
	return kCellOk;
}

u32 PpuKernel::sys_heap_create_heap()
{
	const u32 heap = next_sys_heap_id_++;
	sys_heaps_.push_back(heap);
	return heap;
}

u32 PpuKernel::sys_heap_delete_heap(u32 heap)
{
	const auto it = std::find(sys_heaps_.begin(), sys_heaps_.end(), heap);
	if (it != sys_heaps_.end())
	{
		sys_heaps_.erase(it);
	}
	return kCellOk;
}

u32 PpuKernel::sys_heap_malloc(u32 heap, u32 size)
{
	if (std::find(sys_heaps_.begin(), sys_heaps_.end(), heap) == sys_heaps_.end())
	{
		return 0;
	}
	return alloc_mem(size, 16);
}

u32 PpuKernel::sys_heap_free(u32 heap, u32 addr)
{
	if (std::find(sys_heaps_.begin(), sys_heaps_.end(), heap) == sys_heaps_.end())
	{
		return kCellOk;
	}
	release_mem(addr);
	return kCellOk;
}

u32 PpuKernel::sys_strlen(ppu::PpuState& s, u32 ea)
{
	u32 len = 0;
	while (s.mem.valid(ea + len, 1))
	{
		if (*s.mem.cptr(ea + len) == 0)
		{
			break;
		}
		len++;
	}
	return len;
}

bool PpuKernel::ensure_gcm_label_area(ppu::PpuState& s)
{
	if (gcm_label_addr_ != 0)
	{
		return true;
	}
	const u32 addr = alloc_mem(kGcmLabelAreaSize, 0x10);
	if (addr == 0 || !s.mem.valid(addr, kGcmLabelAreaSize) || s.mem.ptr(addr) == nullptr)
	{
		if (addr != 0)
		{
			release_mem(addr);
		}
		return false;
	}
	std::memset(s.mem.ptr(addr), 0, kGcmLabelAreaSize);
	gcm_label_addr_ = addr;
	if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
	{
		std::fprintf(stderr, "gcm_label_area base=0x%08x size=0x%x\n", addr,
		             kGcmLabelAreaSize);
	}
	return true;
}

void PpuKernel::write_gcm_label(ppu::PpuState& s, u32 offset, u32 value)
{
	if (gcm_label_addr_ == 0 || offset > kGcmLabelAreaSize - 4u)
	{
		return;
	}
	write_be_u32(s, gcm_label_addr_ + offset, value);
}

u32 PpuKernel::read_gcm_label(ppu::PpuState& s, u32 offset) const
{
	if (gcm_label_addr_ == 0 || offset > kGcmLabelAreaSize - 4u)
	{
		return 0;
	}
	const u32 ea = gcm_label_addr_ + offset;
	if (!s.mem.valid(ea, 4))
	{
		return 0;
	}
	return read_be_u32(s, ea);
}

void PpuKernel::retry_gcm_pending_semaphores(ppu::PpuState& s)
{
	for (std::size_t i = 0; i < gcm_pending_semaphores_.size();)
	{
		const rsx::SyncEvent& event = gcm_pending_semaphores_[i];
		if (read_gcm_label(s, event.offset) == event.value)
		{
			gcm_pending_semaphores_.erase(gcm_pending_semaphores_.begin() +
			                              static_cast<std::ptrdiff_t>(i));
		}
		else
		{
			++i;
		}
	}
}

void PpuKernel::process_gcm_sync_events(ppu::PpuState& s,
                                        const std::vector<rsx::SyncEvent>& events)
{
	for (const rsx::SyncEvent& event : events)
	{
		if (event.type == rsx::SyncEventType::label_write)
		{
			if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
			{
				std::fprintf(stderr,
				             "gcm_label_write off=0x%x ea=0x%08x value=0x%08x\n",
				             event.offset, gcm_label_addr_ + event.offset,
				             event.value);
			}
			write_gcm_label(s, event.offset, event.value);
		}
		else if (event.type == rsx::SyncEventType::semaphore_acquire &&
		         read_gcm_label(s, event.offset) != event.value)
		{
			gcm_pending_semaphores_.push_back(event);
		}
	}
	retry_gcm_pending_semaphores(s);
}

void PpuKernel::reset_gcm()
{
	gcm_context_ea_ = 0;
	gcm_control_ea_ = 0;
	gcm_callback_stub_ea_ = 0;
	gcm_callback_desc_ea_ = 0;
	gcm_label_addr_ = 0;
	gcm_pending_semaphores_.clear();
	gcm_io_addr_ = 0;
	gcm_io_size_ = 0;
	gcm_cmd_begin_ = 0;
	gcm_cmd_end_ = 0;
	gcm_cmd_current_ = 0;
	gcm_fifo_.reset();
	gcm_iomap_.unmap_all();
	gcm_pipeline_.reset();
	gcm_draw_calls_ = 0;
	gcm_vertex_bytes_ = 0;
	gcm_index_values_ = 0;
	gcm_flip_count_ = 0;
	gcm_draw_stats_.clear();
	gcm_frame_timing_.clear();
	gcm_flip_status_ = 0;
	gcm_flip_mode_ = 0;
	gcm_vblank_handler_ea_ = 0;
	gcm_flip_handler_ea_ = 0;
	gcm_user_handler_ea_ = 0;
	gcm_next_vblank_ns_ = 0;
	gcm_vblank_count_ = 0;
	std::fill(std::begin(gcm_display_offset_), std::end(gcm_display_offset_), 0u);
	std::fill(std::begin(gcm_display_pitch_), std::end(gcm_display_pitch_), 0u);
	std::fill(std::begin(gcm_display_width_), std::end(gcm_display_width_), 0u);
	std::fill(std::begin(gcm_display_height_), std::end(gcm_display_height_), 0u);
	gcm_tiles_ = {};
	gcm_zculls_ = {};
	gcm_main_mappings_.clear();
	gcm_next_io_page_ = 0;
}

u32 PpuKernel::cell_gcm_init_body(ppu::PpuState& s, u32 context_ea, u32 cmd_size,
                                  u32 io_size, u32 io_addr)
{
	// _cellGcmInitBody(context**, cmdSize, ioSize, ioAddress): create the
	// guest-visible context/control blocks and point the caller's global at the
	// context. RPCS3 maps `ioAddress` to IO offset 0; the same arithmetic is
	// used by cellGcmAddressToOffset below.
	if (context_ea == 0 || !s.mem.valid(context_ea, 4))
	{
		return kCellEfault;
	}
	if (gcm_context_ea_ == 0)
	{
		gcm_context_ea_ = alloc_mem(0x100, 0x100);
	}
	if (gcm_control_ea_ == 0)
	{
		gcm_control_ea_ = alloc_mem(0x100, 0x100);
	}
	if (gcm_callback_stub_ea_ == 0)
	{
		gcm_callback_stub_ea_ = alloc_mem(0x20, 0x10);
	}
	if (gcm_context_ea_ == 0 || gcm_control_ea_ == 0 ||
	    gcm_callback_stub_ea_ == 0 || !ensure_gcm_label_area(s))
	{
		return kCellEnomem;
	}

	// The guest's libgcm calls CellGcmContextData.callback when the command
	// buffer fills. RPCS3 exposes its HLE cellGcmCallback as a PPU function
	// descriptor; reproduce that shape here. The callback descriptor points at
	// a trampoline whose second word is `blr`, so a far-jump dispatch runs the
	// HLE body and then returns through the guest's LR (the bctrl site).
	const u32 stub = gcm_callback_stub_ea_;
	gcm_callback_desc_ea_ = stub + 8;
	write_be_u32(s, stub + 0, 0);
	write_be_u32(s, stub + 4, 0x4e800020u); // blr
	write_be_u32(s, stub + 8, stub);
	write_be_u32(s, stub + 12, 0);
	if (s.far_jumps != nullptr)
	{
		s.far_jumps->add_export(stub, "cellGcmSys",
		                        device::generate_fnid("cellGcmCallback"));
	}

	const u32 size = cmd_size != 0 ? cmd_size : kGcmDefaultCommandSize;
	const u32 reserve = size > kGcmCommandBufferReserve * 2
	                        ? kGcmCommandBufferReserve
	                        : 0;
	gcm_io_addr_ = io_addr;
	gcm_io_size_ = io_size;
	gcm_iomap_.unmap_all();
	const u32 io_pages = static_cast<u32>(
	    (static_cast<u64>(io_size) + rsx::kIomapPageSize - 1) >> rsx::kIomapPageShift);
	gcm_iomap_.map_pages(0, io_addr, io_pages);
	gcm_next_io_page_ = io_pages;
	auto address_context = rsx::make_memory_address_context(
	    s.mem, kGcmLocalSize, static_cast<u32>(memory::MemorySpace::kRamSize),
	    &gcm_iomap_);
	address_context.host_range_valid = [&mem = s.mem](u32 ea, u32 size) {
		return mem.valid(ea, size);
	};
	gcm_pipeline_ = std::make_unique<rsx::DrawPipeline>(address_context);
	gcm_cmd_begin_ = io_addr + reserve;
	gcm_cmd_end_ = io_addr + size - 4;
	gcm_cmd_current_ = gcm_cmd_begin_;

	write_be_u32(s, gcm_context_ea_ + 0, gcm_cmd_begin_);
	write_be_u32(s, gcm_context_ea_ + 4, gcm_cmd_end_);
	write_be_u32(s, gcm_context_ea_ + 8, gcm_cmd_current_);
	write_be_u32(s, gcm_context_ea_ + 12, gcm_callback_desc_ea_);
	write_be_u32(s, context_ea, gcm_context_ea_);

	// CellGcmControl: put/get/ref are big-endian words. The sample waits for
	// get == 0x1000 immediately after init.
	write_be_u32(s, gcm_control_ea_ + 0, kGcmCommandBufferReserve);
	write_be_u32(s, gcm_control_ea_ + 4, kGcmCommandBufferReserve);
	write_be_u32(s, gcm_control_ea_ + 8, 0);

	gcm_flip_status_ = 0;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_callback(ppu::PpuState& s, u32 context_ea, u32 /*count*/)
{
	// cellGcmCallback(context, count): the command buffer is full. Flush the
	// current position through the RSX command processor, then restart at the
	// reserved beginning of the IO buffer. There is no renderer attached yet.
	if (context_ea == 0 || !s.mem.valid(context_ea, 16) ||
	    gcm_control_ea_ == 0 || !s.mem.valid(gcm_control_ea_, 12))
	{
		return kCellEfault;
	}
	const u32 current = read_be_u32(s, context_ea + 8);
	if (!consume_gcm_commands(s, current))
	{
		return kCellEfault;
	}

	write_be_u32(s, context_ea + 0, gcm_cmd_begin_);
	write_be_u32(s, context_ea + 4, gcm_cmd_end_);
	write_be_u32(s, context_ea + 8, gcm_cmd_begin_);
	gcm_cmd_current_ = gcm_cmd_begin_;

	const u32 new_offset = gcm_cmd_begin_ - gcm_io_addr_;
	write_be_u32(s, gcm_control_ea_ + 0, new_offset);
	write_be_u32(s, gcm_control_ea_ + 4, new_offset);
	return kCellOk;
}

bool PpuKernel::consume_gcm_commands(ppu::PpuState& s, u32 current_ea)
{
	if (gcm_io_size_ == 0)
	{
		return true;
	}
	if (current_ea < gcm_io_addr_ ||
	    static_cast<u64>(current_ea) >
	        static_cast<u64>(gcm_io_addr_) + gcm_io_size_)
	{
		return false;
	}

	const bool wrapped = current_ea < gcm_cmd_current_;
	u32 start_ea = gcm_cmd_current_;
	if (wrapped)
	{
		if (current_ea < gcm_cmd_begin_ ||
		    gcm_cmd_current_ < gcm_cmd_begin_ ||
		    static_cast<u64>(gcm_cmd_end_) + 4u >
		        static_cast<u64>(gcm_io_addr_) + gcm_io_size_)
		{
			return false;
		}
		start_ea = gcm_cmd_begin_;
	}
	const u32 size = current_ea - start_ea;
	if ((size & 3u) != 0 || !s.mem.valid(start_ea, size))
	{
		return false;
	}
	if (size == 0)
	{
		gcm_cmd_current_ = current_ea;
		return true;
	}

	const u32 begin_offset = start_ea - gcm_io_addr_;
	const u32 end_offset = current_ea - gcm_io_addr_;
	const u32 window_mask = rsx::kDmaWindowSize - 1;
	const u8* source = s.mem.cptr(start_ea);
	if (source == nullptr)
	{
		return false;
	}
	gcm_fifo_.set_get(begin_offset & window_mask);
	for (u32 i = 0; i < size; ++i)
	{
		gcm_fifo_.window_ptr((begin_offset + i) & window_mask)[0] = source[i];
	}
	gcm_fifo_.set_put(end_offset & window_mask);
	if (gcm_pipeline_ == nullptr)
	{
		return false;
	}
	auto address_context = rsx::make_memory_address_context(
	    s.mem, kGcmLocalSize, static_cast<u32>(memory::MemorySpace::kRamSize),
	    &gcm_iomap_);
	address_context.host_range_valid = [&mem = s.mem](u32 ea, u32 bytes) {
		return mem.valid(ea, bytes);
	};
	const std::vector<rsx::ResolvedDraw> draws = gcm_pipeline_->run(gcm_fifo_);
	process_gcm_sync_events(s, gcm_pipeline_->take_sync_events());
	const rsx::IndexArrayType index_type = gcm_pipeline_->vertex_state().index_type;
	for (const rsx::ResolvedDraw& draw : draws)
	{
		++gcm_draw_calls_;
		u64 draw_vertex_bytes = 0;
		u64 draw_index_values = 0;
		for (const rsx::ResolvedRange& range : draw.ranges)
		{
			for (const rsx::ResolvedBlock& block : range.blocks)
			{
				if (block.size != 0 && s.mem.valid(block.ea, block.size) &&
				    s.mem.cptr(block.ea) != nullptr)
				{
					draw_vertex_bytes += block.size;
				}
			}
			draw_index_values += rsx::read_range_indices(address_context, range,
			                                             index_type).size();
		}
		gcm_vertex_bytes_ += draw_vertex_bytes;
		gcm_index_values_ += draw_index_values;
		gcm_draw_stats_.observe(draw, draw_index_values, draw_vertex_bytes);
	}
	gcm_cmd_current_ = current_ea;
	return true;
}

bool PpuKernel::service_gcm(ppu::PpuState& s)
{
	if (gcm_control_ea_ == 0 || gcm_context_ea_ == 0 || gcm_io_size_ == 0 ||
	    !s.mem.valid(gcm_control_ea_, 12) || !s.mem.valid(gcm_context_ea_, 16))
	{
		return false;
	}

	const u32 put = read_be_u32(s, gcm_control_ea_ + 0);
	if (put > gcm_io_size_)
	{
		return false;
	}
	const u32 current = gcm_io_addr_ + put;
	if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr &&
	    current != gcm_cmd_current_)
	{
		std::fprintf(stderr,
		             "gcm_service put=0x%x current=0x%08x from=0x%08x%s\n", put,
		             current, gcm_cmd_current_,
		             current < gcm_cmd_current_ ? " wrap" : "");
	}
	if (!consume_gcm_commands(s, current))
	{
		return false;
	}
	retry_gcm_pending_semaphores(s);

	u32 reference = 0;
	if (gcm_pipeline_ != nullptr && gcm_pipeline_->take_reference(reference))
	{
		write_be_u32(s, gcm_control_ea_ + 8, reference);
	}
	write_be_u32(s, gcm_control_ea_ + 4, put);
	return true;
}

u32 PpuKernel::cell_gcm_address_to_offset(ppu::PpuState& s, u32 address,
                                          u32 offset_ea)
{
	if (offset_ea == 0 || !s.mem.valid(offset_ea, 4))
	{
		return kCellEfault;
	}

	u32 offset = 0;
	if (address - kGcmLocalAddress < kGcmLocalSize)
	{
		offset = address - kGcmLocalAddress;
	}
	else if (address - gcm_io_addr_ < gcm_io_size_)
	{
		offset = address - gcm_io_addr_;
		if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
		{
			std::fprintf(stderr, "gcm_address_to_offset io 0x%08x -> 0x%x\n", address,
			             offset);
		}
	}
	else
	{
		bool mapped = false;
		for (const GcmMainMemoryMapping& mapping : gcm_main_mappings_)
		{
			if (address - mapping.ea < mapping.size)
			{
				offset = mapping.io_offset + (address - mapping.ea);
				mapped = true;
				break;
			}
		}
		if (!mapped)
		{
			if (std::getenv("CELLFORGE_TRACE_GCM") != nullptr)
			{
				std::fprintf(stderr,
				             "gcm_address_to_offset failed address=0x%08x io=0x%08x+0x%x\n",
				             address, gcm_io_addr_, gcm_io_size_);
			}
			return kCellGcmErrorFailure;
		}
	}

	write_be_u32(s, offset_ea, offset);
	return kCellOk;
}

u32 PpuKernel::cell_gcm_get_configuration(ppu::PpuState& s, u32 config_ea)
{
	if (config_ea == 0 || !s.mem.valid(config_ea, 24))
	{
		return kCellEfault;
	}
	write_be_u32(s, config_ea + 0, kGcmLocalAddress);
	write_be_u32(s, config_ea + 4, gcm_io_addr_);
	write_be_u32(s, config_ea + 8, kGcmLocalSize);
	write_be_u32(s, config_ea + 12, gcm_io_size_);
	write_be_u32(s, config_ea + 16, 650000000);
	write_be_u32(s, config_ea + 20, 500000000);
	return kCellOk;
}

u32 PpuKernel::cell_gcm_get_control_register() const
{
	return gcm_control_ea_;
}

u32 PpuKernel::cell_gcm_get_label_address(u32 index) const
{
	return gcm_label_addr_ + ((index & 0xffu) * 0x10u);
}

u64 PpuKernel::cell_gcm_get_time_stamp(u32 index) const
{
	if (index >= 2048)
	{
		return 0;
	}
	return guest_time() / 1000;
}

u32 PpuKernel::cell_gcm_get_default_command_word_size() const
{
	return kGcmDefaultCommandSize;
}

u32 PpuKernel::cell_gcm_get_default_segment_word_size() const
{
	return kGcmDefaultSegmentSize;
}

u32 PpuKernel::cell_gcm_set_default_fifo_size(u32 /*buffer_size*/,
                                              u32 /*segment_size*/)
{
	return kCellOk;
}

u32 PpuKernel::cell_gcm_set_display_buffer(u32 id, u32 offset, u32 pitch,
                                           u32 width, u32 height)
{
	if (id > 7)
	{
		return kCellGcmErrorFailure;
	}
	gcm_display_offset_[id] = offset;
	gcm_display_pitch_[id] = pitch;
	gcm_display_width_[id] = width;
	gcm_display_height_[id] = height;
	return kCellOk;
}

void PpuKernel::service_gcm_vblank(ppu::PpuState& s)
{
	if (gcm_vblank_handler_ea_ == 0)
	{
		return;
	}
	if (gcm_next_vblank_ns_ == 0)
	{
		gcm_next_vblank_ns_ = guest_time_ns_ + gcm_vblank_period_ns_;
	}
	if (guest_time_ns_ < gcm_next_vblank_ns_)
	{
		return;
	}
	++gcm_vblank_count_;
	gcm_next_vblank_ns_ += gcm_vblank_period_ns_;
	run_guest_callback(s, gcm_vblank_handler_ea_, 0, 0, 0);
}

void PpuKernel::publish_gcm_frame(u32 id)
{
	if (!frame_callback_ || stop_requested_)
		return;

	GcmFrame frame;
	frame.number = gcm_flip_count_;
	frame.display_id = id;
	frame.offset = gcm_display_offset_[id];
	frame.pitch = gcm_display_pitch_[id];
	frame.width = gcm_display_width_[id];
	frame.height = gcm_display_height_[id];
	frame.guest_ns = guest_time_ns_;

	if (gcm_pipeline_)
	{
		const rsx::CpuRasterResult& image = gcm_pipeline_->shader_capture().presented_cpu_frame();
		const std::size_t expected = static_cast<std::size_t>(image.width) * image.height * 4;
		if (image.valid && image.width != 0 && image.height != 0 && image.rgba8.size() >= expected)
		{
			frame.rgba8 = image.rgba8.data();
			frame.image_width = image.width;
			frame.image_height = image.height;
		}
	}

	if (!frame_callback_(frame))
	{
		sysutil_host_drawing_end();
		stop_requested_ = true;
		return;
	}
	sysutil_host_drawing_begin();
}

u32 PpuKernel::cell_gcm_get_flip_status() const
{
	return gcm_flip_status_;
}

u32 PpuKernel::cell_gcm_reset_flip_status()
{
	gcm_flip_status_ = 1; // CELL_GCM_DISPLAY_FLIP_STATUS_WAITING
	return kCellOk;
}

u32 PpuKernel::cell_gcm_set_flip_mode(u32 mode)
{
	gcm_flip_mode_ = mode;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_get_tiled_pitch_size(u32 size) const
{
	static constexpr u32 tiled_pitches[] = {
	    0x00000000, 0x00000200, 0x00000300, 0x00000400, 0x00000500,
	    0x00000600, 0x00000700, 0x00000800, 0x00000a00, 0x00000c00,
	    0x00000d00, 0x00000e00, 0x00001000, 0x00001400, 0x00001800,
	    0x00001a00, 0x00001c00, 0x00002000, 0x00002800, 0x00003000,
	    0x00003400, 0x00003800, 0x00004000, 0x00005000, 0x00006000,
	    0x00006800, 0x00007000, 0x00008000, 0x0000a000, 0x0000c000,
	    0x0000d000, 0x0000e000, 0x00010000,
	};
	for (std::size_t i = 0; i + 1 < std::size(tiled_pitches); ++i)
	{
		if (tiled_pitches[i] < size && size <= tiled_pitches[i + 1])
		{
			return tiled_pitches[i + 1];
		}
	}
	return 0;
}

u32 PpuKernel::cell_gcm_set_tile_info(u32 index, u32 location, u32 offset,
                                      u32 size, u32 pitch, u32 comp, u32 base,
                                      u32 bank)
{
	if (index >= gcm_tiles_.size() || base >= 2048 || bank >= 4)
	{
		return kCellGcmErrorInvalidValue;
	}
	if ((offset & 0xffffu) != 0 || (size & 0xffffu) != 0 ||
	    (pitch & 0xffu) != 0)
	{
		return kCellGcmErrorInvalidAlignment;
	}
	if (location >= 2 || (comp != 0 && (comp < 7 || comp > 12)))
	{
		return kCellGcmErrorInvalidEnum;
	}

	GcmTileInfo& tile = gcm_tiles_[index];
	tile.location = location;
	tile.offset = offset;
	tile.size = size;
	tile.pitch = pitch;
	tile.comp = comp;
	tile.base = base;
	tile.bank = bank;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_bind_tile(u32 index)
{
	if (index >= gcm_tiles_.size())
	{
		return kCellGcmErrorInvalidValue;
	}
	gcm_tiles_[index].bound = true;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_unbind_tile(u32 index)
{
	if (index >= gcm_tiles_.size())
	{
		return kCellGcmErrorInvalidValue;
	}
	gcm_tiles_[index].bound = false;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_bind_zcull(u32 index, u32 offset, u32 width,
                                   u32 height, u32 cull_start, u32 z_format,
                                   u32 aa_format, u32 zcull_dir,
                                   u32 zcull_format, u32 s_func, u32 s_ref,
                                   u32 s_mask)
{
	if (index >= gcm_zculls_.size())
	{
		return kCellGcmErrorInvalidValue;
	}
	GcmZcullInfo& zcull = gcm_zculls_[index];
	zcull.offset = offset;
	zcull.width = width;
	zcull.height = height;
	zcull.cull_start = cull_start;
	zcull.z_format = z_format;
	zcull.aa_format = aa_format;
	zcull.zcull_dir = zcull_dir;
	zcull.zcull_format = zcull_format;
	zcull.s_func = s_func;
	zcull.s_ref = s_ref;
	zcull.s_mask = s_mask;
	zcull.bound = true;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_unbind_zcull(u32 index)
{
	if (index >= gcm_zculls_.size())
	{
		return kCellGcmErrorInvalidValue;
	}
	gcm_zculls_[index].bound = false;
	return kCellOk;
}

u32 PpuKernel::cell_gcm_map_main_memory(ppu::PpuState& s, u32 ea, u32 size,
                                        u32 offset_ea)
{
	if (offset_ea == 0 || !s.mem.valid(offset_ea, 4))
	{
		return kCellEfault;
	}
	if (gcm_io_size_ == 0)
	{
		return kCellGcmErrorFailure;
	}
	if (size == 0 || (ea & rsx::kIomapPageMask) != 0 ||
	    (size & rsx::kIomapPageMask) != 0)
	{
		return kCellGcmErrorFailure;
	}
	for (const GcmMainMemoryMapping& mapping : gcm_main_mappings_)
	{
		if (ea < mapping.ea + mapping.size && mapping.ea < ea + size)
		{
			return kCellGcmErrorFailure;
		}
	}
	const u32 pages = size >> rsx::kIomapPageShift;
	if (pages == 0 || static_cast<u64>(gcm_next_io_page_) + pages >
	                     rsx::kIomapPageCount)
	{
		return kCellGcmErrorFailure;
	}

	const u32 io_offset = gcm_next_io_page_ << rsx::kIomapPageShift;
	gcm_iomap_.map_pages(gcm_next_io_page_, ea, pages);
	gcm_main_mappings_.push_back({ea, io_offset, size});
	gcm_next_io_page_ += pages;
	write_be_u32(s, offset_ea, io_offset);
	return kCellOk;
}

u32 PpuKernel::cell_gcm_set_flip_command(ppu::PpuState& s, u32 ctx_ea, u32 id)
{
	if (id > 7)
	{
		return kCellGcmErrorFailure;
	}
	if (gcm_io_size_ != 0 &&
	    (ctx_ea == 0 || !s.mem.valid(ctx_ea, 16) ||
	     !consume_gcm_commands(s, read_be_u32(s, ctx_ea + 8))))
	{
		return kCellEfault;
	}
	if (!ensure_gcm_label_area(s))
	{
		return kCellEnomem;
	}
	write_gcm_label(s, 0x10, 0);
	retry_gcm_pending_semaphores(s);
	++gcm_flip_count_;
	gcm_frame_timing_.record_flip(rsx::host_now_ns(), guest_time_ns_);
	gcm_flip_status_ = 0; // completed immediately; no RSX consumer yet
	publish_gcm_frame(id);
	run_guest_callback(s, gcm_flip_handler_ea_, 0, 0, 0);
	return kCellOk;
}

u32 PpuKernel::cell_gcm_set_flip_command_with_wait_label(
    ppu::PpuState& s, u32 ctx_ea, u32 id, u32 /*label_index*/, u32 /*label_value*/)
{
	if (id > 7)
	{
		return kCellGcmErrorFailure;
	}
	if (gcm_io_size_ != 0 &&
	    (ctx_ea == 0 || !s.mem.valid(ctx_ea, 16) ||
	     !consume_gcm_commands(s, read_be_u32(s, ctx_ea + 8))))
	{
		return kCellEfault;
	}
	if (!ensure_gcm_label_area(s))
	{
		return kCellEnomem;
	}
	write_gcm_label(s, 0x10, 0);
	retry_gcm_pending_semaphores(s);
	++gcm_flip_count_;
	gcm_frame_timing_.record_flip(rsx::host_now_ns(), guest_time_ns_);
	gcm_flip_status_ = 0;
	publish_gcm_frame(id);
	run_guest_callback(s, gcm_flip_handler_ea_, 0, 0, 0);
	return kCellOk;
}

u32 PpuKernel::cell_gcm_func15(u32 /*ctx_ea*/)
{
	return kCellOk;
}

std::string PpuKernel::cell_gcm_stats_json() const
{
	const rsx::CommandTrace* trace = gcm_pipeline_ ? &gcm_pipeline_->command_trace() : nullptr;
	const u64 invalid_primitives = gcm_pipeline_ ? gcm_pipeline_->invalid_primitive_count() : 0;
	return rsx::to_rsx_stats_json(gcm_draw_stats_, gcm_frame_timing_, invalid_primitives,
	                              trace ? trace->capacity() : 0,
	                              trace ? trace->total_entries() : 0,
	                              trace ? trace->dropped_entries() : 0);
}

std::string PpuKernel::cell_gcm_command_trace_json() const
{
	return gcm_pipeline_ ? gcm_pipeline_->command_trace().to_json() : std::string{};
}

namespace {

bool video_out_resolution_info(u32 id, u32& width, u32& height)
{
	switch (id)
	{
	case kCellVideoOutResolution1080:       width = 1920; height = 1080; return true;
	case kCellVideoOutResolution720:        width = 1280; height = 720;  return true;
	case kCellVideoOutResolution480:        width = 720;  height = 480;  return true;
	case kCellVideoOutResolution576:        width = 720;  height = 576;  return true;
	case kCellVideoOutResolution1600x1080:  width = 1600; height = 1080; return true;
	case kCellVideoOutResolution1440x1080:  width = 1440; height = 1080; return true;
	case kCellVideoOutResolution1280x1080:  width = 1280; height = 1080; return true;
	case kCellVideoOutResolution960x1080:   width = 960;  height = 1080; return true;
	case 0x64:                              width = 1360; height = 768;  return true;
	case 0x81:                              width = 1280; height = 1470; return true;
	case 0x82:                              width = 1920; height = 1080; return true;
	case 0x83:                              width = 1920; height = 2205; return true;
	case 0x88:                              width = 1024; height = 1470; return true;
	case 0x89:                              width = 960;  height = 1470; return true;
	case 0x8a:                              width = 800;  height = 1470; return true;
	case 0x8b:                              width = 640;  height = 1470; return true;
	case 0x91:                              width = 1280; height = 1470; return true;
	case 0x92:                              width = 1920; height = 1080; return true;
	case 0x98:                              width = 1024; height = 1470; return true;
	case 0x99:                              width = 960;  height = 1470; return true;
	case 0x9a:                              width = 800;  height = 1470; return true;
	case 0x9b:                              width = 640;  height = 1470; return true;
	case 0xa1:                              width = 1920; height = 1080; return true;
	default:                                return false;
	}
}

} // namespace

u32 PpuKernel::cell_video_out_get_state(ppu::PpuState& s, u32 video_out,
                                        u32 device_index, u32 state_ea)
{
	if (state_ea == 0 || !s.mem.valid(state_ea, 16))
	{
		return kCellEfault;
	}
	if (video_out == 1) // CELL_VIDEO_OUT_SECONDARY
	{
		write_be_u32(s, state_ea + 0, kCellVideoOutOutputStateDisabled << 24);
		write_be_u32(s, state_ea + 4, 0);
		write_be_u32(s, state_ea + 8, 0);
		write_be_u32(s, state_ea + 12, 0);
		return kCellOk;
	}
	if (video_out != 0) // CELL_VIDEO_OUT_PRIMARY
	{
		return kCellVideoOutErrorUnsupportedVideoOut;
	}
	if (device_index != 0)
	{
		return kCellVideoOutErrorDeviceNotFound;
	}

	write_be_u32(s, state_ea + 0,
	             (kCellVideoOutOutputStateEnabled << 24) |
	                 (kCellVideoOutColorSpaceRgb << 16));
	write_be_u32(s, state_ea + 4, 0);
	write_be_u32(s, state_ea + 8,
	             (video_out_resolution_id_ << 24) |
	                 (kCellVideoOutScanModeProgressive << 16) |
	                 video_out_aspect_);
	write_be_u32(s, state_ea + 12, kCellVideoOutRefreshRate5994Hz);
	return kCellOk;
}

u32 PpuKernel::cell_video_out_get_resolution(ppu::PpuState& s, u32 resolution_id,
                                             u32 resolution_ea)
{
	if (resolution_ea == 0 || !s.mem.valid(resolution_ea, 4))
	{
		return kCellEfault;
	}
	u32 width = 0;
	u32 height = 0;
	if (!video_out_resolution_info(resolution_id, width, height))
	{
		return kCellVideoOutErrorIllegalParameter;
	}
	write_be_u32(s, resolution_ea, (width << 16) | height);
	return kCellOk;
}

u32 PpuKernel::cell_video_out_configure(ppu::PpuState& s, u32 /*video_out*/,
                                        u32 config_ea, u32 /*option_ea*/,
                                        u32 /*wait_for_event*/)
{
	if (config_ea == 0 || !s.mem.valid(config_ea, 16))
	{
		return kCellEfault;
	}

	const u32 pitch = read_be_u32(s, config_ea + 12);
	if (pitch == 0)
	{
		return kCellVideoOutErrorParameterOutOfRange;
	}

	const u32 head = read_be_u32(s, config_ea);
	const u32 resolution_id = (head >> 24) & 0xffu;
	const u32 format = (head >> 16) & 0xffu;
	u32 aspect = (head >> 8) & 0xffu;

	if (resolution_id == 0x92 || resolution_id == 0xa1)
	{
		return kCellVideoOutErrorIllegalConfiguration;
	}

	u32 width = 0;
	u32 height = 0;
	if (!video_out_resolution_info(resolution_id, width, height) ||
	    resolution_id >= 0x81)
	{
		return kCellVideoOutErrorUnsupportedDisplayMode;
	}

	if (aspect != kCellVideoOutAspect4x3 && aspect != kCellVideoOutAspect16x9)
	{
		aspect = kCellVideoOutAspect16x9; // resolve AUTO/unknown to 16:9
	}

	video_out_resolution_id_ = resolution_id;
	video_out_aspect_ = aspect;
	video_out_format_ = format;
	video_out_pitch_ = pitch;
	return kCellOk;
}

u32 PpuKernel::cell_sysutil_register_callback(u32 slot, u32 func, u32 userdata)
{
	if (slot >= 4)
	{
		return kCellSysutilErrorValue;
	}
	sysutil_callbacks_[slot] = func;
	sysutil_userdata_[slot] = userdata;
	return kCellOk;
}

u32 PpuKernel::cell_sysutil_unregister_callback(u32 slot)
{
	// cellSysutilUnregisterCallback(slot): RPCS3 clears one of the four
	// callback slots, rejecting out-of-range indices with ERROR_VALUE.
	if (slot >= 4)
	{
		return kCellSysutilErrorValue;
	}
	sysutil_callbacks_[slot] = 0;
	sysutil_userdata_[slot] = 0;
	return kCellOk;
}

u32 PpuKernel::sysutil_send_system_cmd(u64 status, u64 param)
{
	if (status == kCellSysutilDrawingBegin)
	{
		if (sysutil_drawing_cb_started_)
		{
			return kCellSysutilErrorBusy;
		}
		sysutil_drawing_cb_started_ = true;
	}
	else if (status == kCellSysutilDrawingEnd)
	{
		if (!sysutil_drawing_cb_started_)
		{
			return kCellSysutilErrorValue;
		}
		sysutil_drawing_cb_started_ = false;
	}

	u32 count = 0;
	for (u32 slot = 0; slot < 4; ++slot)
	{
		const u32 func = sysutil_callbacks_[slot];
		if (func == 0)
		{
			continue;
		}
		sysutil_pending_callbacks_.push_back(
		    SysutilCallbackCall{func, status, param, sysutil_userdata_[slot]});
		++count;
	}
	return count;
}

u32 PpuKernel::sysutil_host_drawing_begin()
{
	if (sysutil_host_drawing_active_ || !has_sysutil_callback(sysutil_callbacks_))
		return kCellOk;
	const u32 result = sysutil_send_system_cmd(kCellSysutilDrawingBegin, 0);
	if (sysutil_send_failed(result))
		return result;
	sysutil_host_drawing_active_ = true;
	return result;
}

u32 PpuKernel::sysutil_host_drawing_end()
{
	if (!sysutil_host_drawing_active_)
		return kCellOk;
	sysutil_host_drawing_active_ = false;
	if (!has_sysutil_callback(sysutil_callbacks_))
		return kCellOk;
	return sysutil_send_system_cmd(kCellSysutilDrawingEnd, 0);
}

u32 PpuKernel::sysutil_host_open_system_menu()
{
	if (sysutil_host_menu_active_ || !has_sysutil_callback(sysutil_callbacks_))
		return kCellOk;
	u32 result = sysutil_host_drawing_begin();
	if (sysutil_send_failed(result))
		return result;
	result = sysutil_send_system_cmd(kCellSysutilSystemMenuOpen, 0);
	if (sysutil_send_failed(result))
		return result;
	sysutil_host_menu_active_ = true;
	return result;
}

u32 PpuKernel::sysutil_host_close_system_menu()
{
	if (!sysutil_host_menu_active_)
		return kCellOk;
	sysutil_host_menu_active_ = false;
	if (!has_sysutil_callback(sysutil_callbacks_))
		return kCellOk;
	const u32 result = sysutil_send_system_cmd(kCellSysutilSystemMenuClose, 0);
	if (sysutil_send_failed(result))
		return result;
	return sysutil_host_drawing_end();
}

u32 PpuKernel::sysutil_host_request_exit_game()
{
	if (sysutil_host_exit_requested_ || !has_sysutil_callback(sysutil_callbacks_))
		return kCellOk;
	u32 result = sysutil_host_drawing_end();
	if (sysutil_send_failed(result))
		return result;
	result = sysutil_send_system_cmd(kCellSysutilRequestExitGame, 0);
	if (sysutil_send_failed(result))
		return result;
	sysutil_host_exit_requested_ = true;
	return result;
}

u32 PpuKernel::cell_sysutil_check_callback(ppu::PpuState& s)
{
	while (!sysutil_pending_callbacks_.empty())
	{
		const SysutilCallbackCall call = sysutil_pending_callbacks_.front();
		sysutil_pending_callbacks_.erase(sysutil_pending_callbacks_.begin());
		++sysutil_callback_read_count_;
		if (!run_guest_callback(s, call.func, call.status, call.param,
		                        call.userdata))
		{
			return kCellSysutilErrorValue;
		}
	}
	return kCellOk;
}

u32 PpuKernel::cell_sysutil_get_system_param_int(ppu::PpuState& s, u32 id, u32 value_ea)
{
	if (value_ea == 0)
	{
		return kCellSysutilErrorValue;
	}
	if (!s.mem.valid(value_ea, 4))
	{
		return kCellEfault;
	}
	u32 value = 0;
	switch (id)
	{
	case 0x0111: value = 1; break; // LANG: English (US)
	case 0x0112: value = 1; break; // ENTER_BUTTON_ASSIGN: cross
	case 0x0114: value = 0; break; // DATE_FORMAT
	case 0x0115: value = 1; break; // TIME_FORMAT: 24-hour
	case 0x0116: value = 180; break; // TIMEZONE (RPCS3 default)
	case 0x0117: value = 0; break; // SUMMERTIME
	case 0x0121: value = 0; break; // GAME_PARENTAL_LEVEL
	case 0x0122: value = 1; break; // LICENSE_AREA: SCEA
	case 0x0123: value = 0; break; // GAME_PARENTAL_LEVEL0_RESTRICT
	case 0x0141: value = 0; break; // CURRENT_USER_HAS_NP_ACCOUNT
	case 0x0151: value = 0; break; // CAMERA_PLFREQ
	case 0x0152: value = 1; break; // PAD_RUMBLE
	case 0x0153: value = 0; break; // KEYBOARD_TYPE
	case 0x0154: value = 0; break; // JAPANESE_KEYBOARD_ENTRY_METHOD
	case 0x0155: value = 0; break; // CHINESE_KEYBOARD_ENTRY_METHOD
	case 0x0156: value = 0; break; // PAD_AUTOOFF
	case 0x0157: value = 0; break; // MAGNETOMETER
	default:
		return kCellSysutilErrorValue;
	}
	write_be_u32(s, value_ea, value);
	return kCellOk;
}

u32 PpuKernel::cell_sysutil_get_system_param_string(ppu::PpuState& s, u32 id,
                                                    u32 buf_ea, u64 size)
{
	constexpr u32 kNicknameSize = 0x80;
	constexpr u32 kUsernameSize = 0x40;
	u32 expected = 0;
	std::string value;
	switch (id)
	{
	case 0x0113: // NICKNAME
		expected = kNicknameSize;
		value = "CellForge";
		break;
	case 0x0131: // CURRENT_USERNAME
		expected = kUsernameSize;
		value = "CellForge";
		{
			const s32 index = find_fs_file("/dev_hdd0/home/00000001/localusername");
			if (index >= 0 &&
			    materialize_fs_file(static_cast<std::size_t>(index)))
			{
				const std::vector<u8>& raw = fs_files_[static_cast<std::size_t>(index)].data;
				const std::size_t end =
				    std::find(raw.begin(), raw.end(), static_cast<u8>(0)) - raw.begin();
				if (end != 0)
				{
					value.assign(reinterpret_cast<const char*>(raw.data()), end);
				}
			}
		}
		break;
	case 0x1008: expected = 4; break;
	case 0x1011:
	case 0x1012: expected = 0x400; break;
	case 0x1024: expected = 0x100; break;
	default:
		return kCellSysutilErrorValue;
	}
	if (buf_ea == 0)
	{
		return kCellSysutilErrorValue;
	}
	if (size != expected)
	{
		return 0x8002b103u; // CELL_SYSUTIL_ERROR_SIZE
	}
	if (!write_guest_string(s, buf_ea, size, value))
	{
		return kCellEfault;
	}
	return kCellOk;
}

u32 PpuKernel::cell_game_boot_check(ppu::PpuState& s, u32 type_ea, u32 attributes_ea,
                                    u32 size_ea, u32 dir_name_ea)
{
	if (type_ea == 0 || attributes_ea == 0 ||
	    !s.mem.valid(type_ea, 4) || !s.mem.valid(attributes_ea, 4))
	{
		return (type_ea == 0 || attributes_ea == 0) ? kCellGameErrorParam : kCellEfault;
	}
	if (size_ea != 0 && !s.mem.valid(size_ea, 12))
	{
		return kCellEfault;
	}
	const bool disc = find_fs_file("/dev_bdvd/PS3_GAME/PARAM.SFO") >= 0;
	if (std::getenv("CELLFORGE_TRACE_GAME") != nullptr)
	{
		std::fprintf(stderr, "game_boot disc=%d param_idx=%d title=\"%s\" files=%zu dirs=%zu\n",
		             disc ? 1 : 0, find_fs_file("/dev_bdvd/PS3_GAME/PARAM.SFO"),
		             title_id_.c_str(), fs_files_.size(), fs_dir_paths_.size());
	}
	if (!disc && dir_name_ea != 0 && !s.mem.valid(dir_name_ea, kCellGameDirNameSize))
	{
		return kCellEfault;
	}
	content_dir_ = disc ? "/dev_bdvd/PS3_GAME" : "/dev_hdd0/game/" + title_id_;
	write_be_u32(s, type_ea, disc ? kCellGameTypeDisc : kCellGameTypeHdd);
	write_be_u32(s, attributes_ea, 0);
	if (size_ea != 0)
	{
		write_be_u32(s, size_ea + 0, 40u * 1024u * 1024u - 256u);
		write_be_u32(s, size_ea + 4, kCellGameSizeKbNotCalc);
		write_be_u32(s, size_ea + 8, 4);
	}
	if (!disc && dir_name_ea != 0)
	{
		std::string dir = title_id_;
		if (dir.size() >= kCellGameDirNameSize)
		{
			dir.resize(kCellGameDirNameSize - 1);
		}
		write_guest_string(s, dir_name_ea, kCellGameDirNameSize, dir);
	}
	return kCellOk;
}

u32 PpuKernel::cell_game_get_param_int(ppu::PpuState& s, u32 id, u32 value_ea)
{
	if (value_ea == 0)
	{
		return kCellGameErrorParam;
	}
	if (!s.mem.valid(value_ea, 4))
	{
		return kCellEfault;
	}
	if (id != kCellGameParamParental && id != kCellGameParamResolution &&
	    id != kCellGameParamSoundFormat)
	{
		return kCellGameErrorInvalidId;
	}
	const char* key = id == kCellGameParamParental ? "PARENTAL_LEVEL"
	                  : id == kCellGameParamResolution ? "RESOLUTION"
	                                                   : "SOUND_FORMAT";
	u32 value = 0;
	const auto it = storage_seed_.params.find(key);
	if (it != storage_seed_.params.end() && it->second.size() >= 4)
	{
		const auto* p = reinterpret_cast<const u8*>(it->second.data());
		value = static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
		        (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
	}
	write_be_u32(s, value_ea, value);
	return kCellOk;
}

u32 PpuKernel::cell_game_get_param_string(ppu::PpuState& s, u32 id, u32 buf_ea,
                                          u64 size)
{
	if (buf_ea == 0 || size == 0)
	{
		return kCellGameErrorParam;
	}
	if (size > 0xffffffffull || !s.mem.valid(buf_ea, static_cast<u32>(size)))
	{
		return kCellEfault;
	}
	auto param = [this](std::string_view key) -> std::string {
		const auto it = storage_seed_.params.find(std::string(key));
		return it == storage_seed_.params.end() ? std::string() : it->second;
	};
	std::string value;
	if (id == kCellGameParamTitle)
	{
		value = param("TITLE");
	}
	else if (id <= 19)
	{
		value = param("TITLE");
	}
	else if (id == kCellGameParamTitleId)
	{
		value = title_id_.empty() ? param("TITLE_ID") : title_id_;
	}
	else if (id == kCellGameParamVersion)
	{
		value = param("VERSION");
	}
	else if (id == 105)
	{
		value = param("PS3_SYSTEM_VER");
	}
	else if (id == 106)
	{
		value = param("APP_VER");
	}
	else
	{
		return kCellGameErrorInvalidId;
	}
	write_guest_string(s, buf_ea, size, value);
	return kCellOk;
}

u32 PpuKernel::cell_game_data_check(ppu::PpuState& s, u32 type, u32 dir_name_ea,
                                    u32 size_ea)
{
	if (type != kCellGameTypeDisc && type != kCellGameTypeHdd &&
	    type != kCellGameTypeGameData)
	{
		return kCellGameErrorParam;
	}
	if (type == kCellGameTypeDisc)
	{
		return kCellGameErrorParam;
	}
	if (dir_name_ea == 0)
	{
		return kCellGameErrorParam;
	}
	std::string name;
	if (!read_guest_cstr(s, dir_name_ea, name) || name.empty() ||
	    name.find('/') != std::string::npos)
	{
		return kCellGameErrorParam;
	}
	if (size_ea != 0 && !s.mem.valid(size_ea, 12))
	{
		return kCellEfault;
	}
	const std::string dir = "/dev_hdd0/game/" + name;
	const bool exists = find_fs_file(dir + "/PARAM.SFO") >= 0;
	if (std::getenv("CELLFORGE_TRACE_GAME") != nullptr)
	{
		std::fprintf(stderr, "game_data_check type=%u name=\"%s\" dir=\"%s\" exists=%d\n",
		             type, name.c_str(), dir.c_str(), exists ? 1 : 0);
	}
	content_dir_ = exists ? dir : std::string();
	if (size_ea != 0)
	{
		write_be_u32(s, size_ea + 0, 40u * 1024u * 1024u - 256u);
		write_be_u32(s, size_ea + 4,
		             exists ? kCellGameSizeKbNotCalc : 0u);
		write_be_u32(s, size_ea + 8, 0);
	}
	return exists ? kCellOk : kCellGameRetNone;
}

u32 PpuKernel::cell_game_content_permit(ppu::PpuState& s, u32 content_info_ea,
                                        u32 usrdir_ea)
{
	if (std::getenv("CELLFORGE_TRACE_GAME") != nullptr)
	{
		std::fprintf(stderr, "game_content_permit title=\"%s\" content=\"%s\"\n",
		             title_id_.c_str(), content_dir_.c_str());
	}
	if (title_id_.empty())
	{
		return kCellGameErrorFailure;
	}
	if (content_info_ea == 0 || usrdir_ea == 0)
	{
		return kCellGameErrorParam;
	}
	if (!s.mem.valid(content_info_ea, kCellGamePathMax) ||
	    !s.mem.valid(usrdir_ea, kCellGamePathMax))
	{
		return kCellEfault;
	}
	std::string content = content_dir_;
	if (content.empty())
	{
		const bool disc = find_fs_file("/dev_bdvd/PS3_GAME/PARAM.SFO") >= 0;
		content = disc ? "/dev_bdvd/PS3_GAME" : "/dev_hdd0/game/" + title_id_;
	}
	write_guest_string(s, content_info_ea, kCellGamePathMax, content);
	write_guest_string(s, usrdir_ea, kCellGamePathMax, content + "/USRDIR");
	return kCellOk;
}

u32 PpuKernel::cell_save_data_get_list_item(ppu::PpuState& s, u32 user_id,
                                            u32 dir_name_ea, u32 dir_stat_ea,
                                            u32 sys_file_param_ea, u32 bind_ea,
                                            u32 size_kb_ea)
{
	if (user_id != 0 && user_id != 1)
	{
		return kCellSaveDataErrorNoUser;
	}
	if (dir_name_ea == 0 || dir_stat_ea == 0 || sys_file_param_ea == 0 ||
	    bind_ea == 0 || size_kb_ea == 0)
	{
		return kCellSaveDataErrorParam;
	}
	std::string dir;
	if (!read_guest_cstr(s, dir_name_ea, dir))
	{
		return kCellSaveDataErrorParam;
	}
	if (!valid_save_data_name(dir, true))
	{
		return kCellSaveDataErrorParam;
	}
	if (!save_data_directory_exists(dir))
	{
		return kCellSaveDataErrorNoData;
	}
	constexpr u32 kDirStatSize = 56;      // 3 * s64 + dirName[32]
	constexpr u32 kSysFileParamSize = 0x610; // CellSaveDataSystemFileParam
	if (!s.mem.valid(dir_stat_ea, kDirStatSize) ||
	    !s.mem.valid(sys_file_param_ea, kSysFileParamSize) ||
	    !s.mem.valid(bind_ea, 4) || !s.mem.valid(size_kb_ea, 4))
	{
		return kCellEfault;
	}
	std::memset(s.mem.ptr(dir_stat_ea), 0, kDirStatSize);
	std::memset(s.mem.ptr(sys_file_param_ea), 0, kSysFileParamSize);
	std::string truncated = dir;
	if (truncated.size() >= kCellSaveDataDirNameMax)
	{
		truncated.resize(kCellSaveDataDirNameMax - 1);
	}
	std::memcpy(s.mem.ptr(dir_stat_ea) + 24, truncated.data(), truncated.size());
	write_be_u32(s, bind_ea, 0);
	write_be_u32(s, size_kb_ea, save_data_size_kb(dir));
	return kCellOk;
}

u32 PpuKernel::cell_save_data_auto(ppu::PpuState& s, bool load, u32 version,
                                   u32 dir_name_ea, u32 err_dialog,
                                   u32 set_buf_ea, u32 func_stat,
                                   u32 func_file, u32 container,
                                   u32 userdata, u32 user_id)
{
	if (!valid_save_data_user(user_id))
	{
		return kCellSaveDataErrorNoUser;
	}
	if (version > 1 || err_dialog > 2 || dir_name_ea == 0 ||
	    set_buf_ea == 0 || func_stat == 0 || func_file == 0)
	{
		return kCellSaveDataErrorParam;
	}
	std::string dir;
	if (!read_guest_cstr(s, dir_name_ea, dir) ||
	    !valid_save_data_name(dir, true))
	{
		return kCellSaveDataErrorParam;
	}
	(void)container;
	return save_data_callback_flow(s, load, dir, set_buf_ea, func_stat,
	                               func_file, userdata);
}

u32 PpuKernel::cell_save_data_fixed(ppu::PpuState& s, bool load, u32 version,
                                    u32 set_list_ea, u32 set_buf_ea,
                                    u32 func_fixed, u32 func_stat,
                                    u32 func_file, u32 container,
                                    u32 userdata, u32 user_id)
{
	if (!valid_save_data_user(user_id))
	{
		return kCellSaveDataErrorNoUser;
	}
	if (version > 1 || set_list_ea == 0 || set_buf_ea == 0 ||
	    func_fixed == 0 || func_stat == 0 || func_file == 0 ||
	    !s.mem.valid(set_list_ea, 16))
	{
		return kCellSaveDataErrorParam;
	}
	(void)container;

	constexpr u32 kScratchSize = 0x1000;
	constexpr u32 kCbResultOff = 0x000;
	constexpr u32 kFixedGetOff = 0x020;
	constexpr u32 kFixedSetOff = 0x080;
	const u32 scratch = alloc_user_memory(kScratchSize, 16);
	if (scratch == 0)
	{
		return kCellSaveDataErrorInternal;
	}
	auto bail = [&](u32 code) {
		free_user_memory(scratch);
		return code;
	};
	std::memset(s.mem.ptr(scratch), 0, kScratchSize);

	if (!s.mem.valid(set_buf_ea, 40))
	{
		return bail(kCellSaveDataErrorParam);
	}
	const u32 list_max = read_be_u32(s, set_buf_ea + 0);
	const u32 buf_size = read_be_u32(s, set_buf_ea + 32);
	const u32 buf_ea = read_be_u32(s, set_buf_ea + 36);

	const std::vector<std::string> dirs = save_data_directories();
	const u32 list_ea = scratch + kFixedGetOff;
	write_be_u32(s, list_ea + 0, static_cast<u32>(dirs.size()));
	write_be_u32(s, list_ea + 4,
	             std::min<u32>(list_max, static_cast<u32>(dirs.size())));
	if (list_max != 0 && buf_size >= list_max * 48 && buf_ea != 0 &&
	    s.mem.valid(buf_ea, list_max * 48))
	{
		write_be_u32(s, list_ea + 8, buf_ea);
	}

	const u32 cb_result = scratch + kCbResultOff;
	const u32 fixed_set = scratch + kFixedSetOff;
	write_be_u32(s, cb_result + 16, userdata);
	if (!run_guest_callback(s, func_fixed, cb_result, list_ea, fixed_set))
	{
		return bail(kCellSaveDataErrorInternal);
	}
	const s32 fixed_res = static_cast<s32>(read_be_u32(s, cb_result));
	if (fixed_res == 1)
	{
		return bail(kCellOk);
	}
	if (fixed_res != 0)
	{
		return bail(kCellSaveDataErrorCbResult);
	}

	const u32 chosen_dir_ea = read_be_u32(s, fixed_set + 0);
	const u32 option = read_be_u32(s, fixed_set + 8);
	if (chosen_dir_ea == 0 || option > 1)
	{
		return bail(kCellSaveDataErrorParam);
	}
	std::string dir;
	if (!read_guest_cstr(s, chosen_dir_ea, dir) ||
	    !valid_save_data_name(dir, true))
	{
		return bail(kCellSaveDataErrorParam);
	}
	const u32 rc = save_data_callback_flow(s, load, dir, set_buf_ea, func_stat,
	                                       func_file, userdata);
	return bail(rc);
}

bool PpuKernel::valid_save_data_user(u32 user_id)
{
	return user_id == 0 || user_id == 1;
}

static u32 save_data_callback_result_error(s32 result)
{
	switch (result)
	{
	case -1: return kCellSaveDataErrorNoSpace;
	case -2: return kCellSaveDataErrorFailure;
	case -3: return kCellSaveDataErrorBroken;
	case -4: return kCellSaveDataErrorNoData;
	default: return kCellSaveDataErrorCbResult;
	}
}

u32 PpuKernel::save_data_selection_flow(ppu::PpuState& s, bool fixed,
                                        u32 set_list_ea, u32 set_buf_ea,
                                        u32 callback, u32 userdata,
                                        std::vector<std::string>& selected,
                                        bool& completed)
{
	selected.clear();
	completed = false;
	if (set_list_ea == 0 || set_buf_ea == 0 || callback == 0 ||
	    !s.mem.valid(set_list_ea, 16) || !s.mem.valid(set_buf_ea, 40))
	{
		return kCellSaveDataErrorParam;
	}

	constexpr u32 kScratchSize = 0x1000;
	constexpr u32 kCbResultOff = 0x000;
	constexpr u32 kListGetOff = 0x020;
	constexpr u32 kSetOff = 0x080;
	constexpr u32 kDirListEntrySize = 48;
	constexpr u32 kMaxDirList = 2048;

	const u32 sort_type = read_be_u32(s, set_list_ea + 0);
	const u32 sort_order = read_be_u32(s, set_list_ea + 4);
	const u32 prefix_ea = read_be_u32(s, set_list_ea + 8);
	const u32 dir_list_max = read_be_u32(s, set_buf_ea + 0);
	const u32 buf_size = read_be_u32(s, set_buf_ea + 32);
	const u32 buf_ea = read_be_u32(s, set_buf_ea + 36);
	if (sort_type > 1 || sort_order > 1 || dir_list_max > kMaxDirList)
	{
		return kCellSaveDataErrorParam;
	}

	std::vector<std::string> prefixes;
	if (prefix_ea != 0)
	{
		std::string prefix;
		if (!read_guest_cstr(s, prefix_ea, prefix, true))
		{
			return kCellSaveDataErrorParam;
		}
		std::size_t begin = 0;
		while (true)
		{
			const std::size_t end = prefix.find('|', begin);
			prefixes.push_back(prefix.substr(begin, end - begin));
			if (end == std::string::npos)
			{
				break;
			}
			begin = end + 1;
		}
	}
	if (prefixes.empty())
	{
		prefixes.emplace_back();
	}

	std::vector<std::string> dirs = save_data_directories();
	dirs.erase(std::remove_if(dirs.begin(), dirs.end(), [&](const std::string& dir) {
		return std::none_of(prefixes.begin(), prefixes.end(),
		                    [&](const std::string& prefix) {
			                    return prefix.empty() || prefix == "*" ||
			                           dir.rfind(prefix, 0) == 0;
		                    });
	}), dirs.end());
	const bool descending = sort_order == 0;
	std::sort(dirs.begin(), dirs.end(), [descending](const std::string& a,
	                                                  const std::string& b) {
		return descending ? a > b : a < b;
	});

	const u32 scratch = alloc_user_memory(kScratchSize, 16);
	if (scratch == 0)
	{
		return kCellSaveDataErrorInternal;
	}
	auto bail = [&](u32 code) {
		free_user_memory(scratch);
		return code;
	};
	std::memset(s.mem.ptr(scratch), 0, kScratchSize);

	const u32 list_get = scratch + kListGetOff;
	const u32 list_count = std::min<u32>(dir_list_max, static_cast<u32>(dirs.size()));
	write_be_u32(s, list_get + 0, static_cast<u32>(dirs.size()));
	write_be_u32(s, list_get + 4, list_count);
	if (list_count != 0 && buf_ea != 0 &&
	    buf_size >= list_count * kDirListEntrySize &&
	    s.mem.valid(buf_ea, list_count * kDirListEntrySize))
	{
		write_be_u32(s, list_get + 8, buf_ea);
		std::memset(s.mem.ptr(buf_ea), 0, list_count * kDirListEntrySize);
		for (u32 i = 0; i < list_count; i++)
		{
			write_guest_string(s, buf_ea + i * kDirListEntrySize,
			                   kCellSaveDataDirNameMax, dirs[i]);
		}
	}

	const u32 cb_result = scratch + kCbResultOff;
	const u32 set_ea = scratch + kSetOff;
	if (!fixed)
	{
		write_be_u32(s, set_ea + 0, 1u);
	}
	write_be_u32(s, cb_result + 16, userdata);
	if (!run_guest_callback(s, callback, cb_result, list_get, set_ea))
	{
		return bail(kCellSaveDataErrorInternal);
	}
	const s32 res = static_cast<s32>(read_be_u32(s, cb_result));
	if (res == 1 || res == 2)
	{
		completed = true;
		return bail(kCellOk);
	}
	if (res != 0)
	{
		return bail(save_data_callback_result_error(res));
	}

	auto add_selected = [&](const std::string& dir) {
		if (!dir.empty() &&
		    std::find(selected.begin(), selected.end(), dir) == selected.end())
		{
			selected.push_back(dir);
		}
	};

	if (fixed)
	{
		const u32 dir_ea = read_be_u32(s, set_ea + 0);
		const u32 option = read_be_u32(s, set_ea + 8);
		if (dir_ea == 0 || option > 1)
		{
			return bail(kCellSaveDataErrorParam);
		}
		std::string dir;
		if (!read_guest_cstr(s, dir_ea, dir) ||
		    !valid_save_data_name(dir, true))
		{
			return bail(kCellSaveDataErrorParam);
		}
		add_selected(dir);
		return bail(kCellOk);
	}

	const u32 fixed_count = read_be_u32(s, set_ea + 8);
	const u32 fixed_list_ea = read_be_u32(s, set_ea + 12);
	const u32 new_data_ea = read_be_u32(s, set_ea + 16);
	const u32 focus = read_be_u32(s, set_ea + 0);
	if (fixed_count > kMaxDirList ||
	    (fixed_count != 0 &&
	     (fixed_list_ea == 0 ||
	      !s.mem.valid(fixed_list_ea, fixed_count * kDirListEntrySize))))
	{
		return bail(kCellSaveDataErrorParam);
	}

	std::vector<std::string> requested;
	for (u32 i = 0; i < fixed_count; i++)
	{
		std::string dir;
		if (!read_guest_cstr(s, fixed_list_ea + i * kDirListEntrySize, dir) ||
		    !valid_save_data_name(dir, true))
		{
			return bail(kCellSaveDataErrorParam);
		}
		requested.push_back(dir);
	}

	std::string new_dir;
	if (new_data_ea != 0)
	{
		if (!s.mem.valid(new_data_ea, 20))
		{
			return bail(kCellSaveDataErrorParam);
		}
		const u32 icon_position = read_be_u32(s, new_data_ea + 0);
		const u32 new_dir_ea = read_be_u32(s, new_data_ea + 4);
		if (icon_position > 1 || new_dir_ea == 0 ||
		    !read_guest_cstr(s, new_dir_ea, new_dir) ||
		    !valid_save_data_name(new_dir, true))
		{
			return bail(kCellSaveDataErrorParam);
		}
	}

	if (!requested.empty())
	{
		for (const std::string& dir : requested)
		{
			if (std::find(dirs.begin(), dirs.end(), dir) != dirs.end())
			{
				add_selected(dir);
			}
		}
		return bail(kCellOk);
	}

	switch (focus)
	{
	case 0:
	{
		const u32 focus_dir_ea = read_be_u32(s, set_ea + 4);
		std::string dir;
		if (focus_dir_ea == 0 || !read_guest_cstr(s, focus_dir_ea, dir) ||
		    !valid_save_data_name(dir, true))
		{
			return bail(kCellSaveDataErrorParam);
		}
		if (std::find(dirs.begin(), dirs.end(), dir) != dirs.end())
		{
			add_selected(dir);
		}
		break;
	}
	case 1:
	case 3:
		if (!dirs.empty())
		{
			add_selected(dirs.front());
		}
		break;
	case 2:
	case 4:
		if (!dirs.empty())
		{
			add_selected(dirs.back());
		}
		break;
	case 5:
		if (new_dir.empty())
		{
			return bail(kCellSaveDataErrorParam);
		}
		add_selected(new_dir);
		break;
	default:
		return bail(kCellSaveDataErrorParam);
	}
	return bail(kCellOk);
}

u32 PpuKernel::save_data_delete_with_done(ppu::PpuState& s,
                                          const std::vector<std::string>& dirs,
                                          u32 func_done, u32 userdata)
{
	if (func_done == 0)
	{
		return kCellSaveDataErrorParam;
	}
	constexpr u32 kScratchSize = 0x200;
	constexpr u32 kCbResultOff = 0x000;
	constexpr u32 kDoneGetOff = 0x020;
	constexpr u32 kDoneGetSize = 108;

	const u32 scratch = alloc_user_memory(kScratchSize, 16);
	if (scratch == 0)
	{
		return kCellSaveDataErrorInternal;
	}
	auto bail = [&](u32 code) {
		free_user_memory(scratch);
		return code;
	};
	std::memset(s.mem.ptr(scratch), 0, kScratchSize);

	const u32 cb_result = scratch + kCbResultOff;
	const u32 done_get = scratch + kDoneGetOff;
	for (const std::string& dir : dirs)
	{
		const bool exists = save_data_directory_exists(dir);
		const u32 size_kb = exists ? save_data_size_kb(dir) : 0u;
		if (exists && !save_data_delete(dir))
		{
			return bail(kCellSaveDataErrorFailure);
		}
		std::memset(s.mem.ptr(cb_result), 0, 20);
		std::memset(s.mem.ptr(done_get), 0, kDoneGetSize);
		write_be_u32(s, cb_result + 16, userdata);
		write_be_u32(s, done_get + 0,
		             exists ? kCellOk : kCellSaveDataErrorNoData);
		write_guest_string(s, done_get + 4, kCellSaveDataDirNameMax, dir);
		write_be_u32(s, done_get + 36, size_kb);
		write_be_u32(s, done_get + 40, 40u * 1024u * 1024u - 256u);
		if (!run_guest_callback(s, func_done, cb_result, done_get))
		{
			return bail(kCellSaveDataErrorInternal);
		}
		const s32 res = static_cast<s32>(read_be_u32(s, cb_result));
		if (res == 1 || res == 2)
		{
			return bail(kCellOk);
		}
		if (res != 0)
		{
			return bail(save_data_callback_result_error(res));
		}
	}
	return bail(kCellOk);
}

u32 PpuKernel::cell_save_data_list(ppu::PpuState& s, bool load, u32 version,
                                   u32 set_list_ea, u32 set_buf_ea,
                                   u32 func_list, u32 func_stat,
                                   u32 func_file, u32 container,
                                   u32 userdata, u32 user_id)
{
	if (!valid_save_data_user(user_id))
	{
		return kCellSaveDataErrorNoUser;
	}
	(void)container;
	if (version > 1 || set_list_ea == 0 || set_buf_ea == 0 ||
	    func_list == 0 || func_stat == 0 || func_file == 0)
	{
		return kCellSaveDataErrorParam;
	}
	std::vector<std::string> selected;
	bool completed = false;
	const u32 selection = save_data_selection_flow(
	    s, false, set_list_ea, set_buf_ea, func_list, userdata, selected,
	    completed);
	if (selection != kCellOk || completed)
	{
		return selection;
	}
	if (selected.empty())
	{
		return kCellSaveDataErrorNoData;
	}
	return save_data_callback_flow(s, load, selected.front(), set_buf_ea,
	                               func_stat, func_file, userdata);
}

u32 PpuKernel::cell_save_data_list_auto(ppu::PpuState& s, bool load,
                                        u32 version, u32 err_dialog,
                                        u32 set_list_ea, u32 set_buf_ea,
                                        u32 func_fixed, u32 func_stat,
                                        u32 func_file, u32 container,
                                        u32 userdata, u32 user_id)
{
	if (!valid_save_data_user(user_id))
	{
		return kCellSaveDataErrorNoUser;
	}
	(void)container;
	if (version > 1 || err_dialog > 2 || set_list_ea == 0 ||
	    set_buf_ea == 0 || func_fixed == 0 || func_stat == 0 ||
	    func_file == 0)
	{
		return kCellSaveDataErrorParam;
	}
	std::vector<std::string> selected;
	bool completed = false;
	const u32 selection = save_data_selection_flow(
	    s, true, set_list_ea, set_buf_ea, func_fixed, userdata, selected,
	    completed);
	if (selection != kCellOk || completed)
	{
		return selection;
	}
	if (selected.empty())
	{
		return kCellSaveDataErrorNoData;
	}
	return save_data_callback_flow(s, load, selected.front(), set_buf_ea,
	                               func_stat, func_file, userdata);
}

u32 PpuKernel::cell_save_data_fixed_delete(ppu::PpuState& s, u32 set_list_ea,
                                           u32 set_buf_ea, u32 func_fixed,
                                           u32 func_done, u32 container,
                                           u32 userdata, u32 user_id)
{
	if (!valid_save_data_user(user_id))
	{
		return kCellSaveDataErrorNoUser;
	}
	(void)container;
	if (set_list_ea == 0 || set_buf_ea == 0 || func_fixed == 0 ||
	    func_done == 0)
	{
		return kCellSaveDataErrorParam;
	}
	std::vector<std::string> selected;
	bool completed = false;
	const u32 selection = save_data_selection_flow(
	    s, true, set_list_ea, set_buf_ea, func_fixed, userdata, selected,
	    completed);
	if (selection != kCellOk)
	{
		return selection;
	}
	if (completed)
	{
		return kCellOk;
	}
	return save_data_delete_with_done(s, selected, func_done, userdata);
}

u32 PpuKernel::cell_save_data_list_delete(ppu::PpuState& s, u32 set_list_ea,
                                          u32 set_buf_ea, u32 func_list,
                                          u32 func_done, u32 container,
                                          u32 userdata, u32 user_id)
{
	if (!valid_save_data_user(user_id))
	{
		return kCellSaveDataErrorNoUser;
	}
	(void)container;
	if (set_list_ea == 0 || set_buf_ea == 0 || func_list == 0 ||
	    func_done == 0)
	{
		return kCellSaveDataErrorParam;
	}
	std::vector<std::string> selected;
	bool completed = false;
	const u32 selection = save_data_selection_flow(
	    s, false, set_list_ea, set_buf_ea, func_list, userdata, selected,
	    completed);
	if (selection != kCellOk)
	{
		return selection;
	}
	if (completed)
	{
		return kCellOk;
	}
	return save_data_delete_with_done(s, selected, func_done, userdata);
}

u32 PpuKernel::cell_save_data_delete(u32 container)
{
	(void)container;
	for (const std::string& dir : save_data_directories())
	{
		save_data_delete(dir);
	}
	return kCellOk;
}

bool PpuKernel::run_guest_callback(ppu::PpuState& caller, u32 func, u64 arg0,
                                   u64 arg1, u64 arg2)
{
	if (func == 0)
	{
		return false;
	}
	constexpr u32 kCallbackStackSize = 0x4000;
	constexpr u64 kReturnSentinel = 0x10000000ull;
	constexpr u64 kStepLimit = 1ull << 20;
	const u32 stack = alloc_user_memory(kCallbackStackSize, 16);
	if (stack == 0)
	{
		return false;
	}

	u64 callback_toc = 0;
	const u32 callback_code =
	    static_cast<u32>(resolve_entry_opd(caller, func, callback_toc));

	ppu::PpuState cb{caller.mem};
	cb.far_jumps = caller.far_jumps;
	cb.kernel = this;
	cb.now_ms = caller.now_ms;
	cb.gpr[1] = stack + kCallbackStackSize;
	cb.gpr[2] = callback_toc != 0 ? callback_toc : caller.gpr[2];
	cb.gpr[3] = arg0;
	cb.gpr[4] = arg1;
	cb.gpr[5] = arg2;
	cb.lr = kReturnSentinel;
	cb.nia = callback_code;

	bool ok = false;
	u64 steps = 0;
	while (steps < kStepLimit)
	{
		if (cb.nia == kReturnSentinel)
		{
			ok = true;
			break;
		}
		const ppu::PpuRunResult part =
		    ppu::ppu_run(cb, std::min<u64>(10000, kStepLimit - steps), &trace_, 0);
		steps += part.steps;
		if (cb.nia == kReturnSentinel ||
		    static_cast<u64>(cb.illegal_pc) == kReturnSentinel)
		{
			ok = true;
			break;
		}
		if (part.step_limit)
		{
			continue;
		}
		if (!cb.halted || part.illegal)
		{
			break;
		}
		const DispatchOutcome outcome = dispatch(cb);
		if (!outcome.handled)
		{
			break;
		}
		if (outcome.result != DispatchResult::Continue &&
		    outcome.result != DispatchResult::ThreadYield)
		{
			break;
		}
		cb.nia += 4;
		cb.syscall = 0;
		cb.halted = false;
	}
	performance_.callback_steps += steps;
	free_user_memory(stack);
	return ok;
}

u32 PpuKernel::save_data_callback_flow(ppu::PpuState& s, bool load,
                                       std::string_view dir_name,
                                       u32 set_buf_ea, u32 func_stat,
                                       u32 func_file, u32 userdata)
{
	constexpr u32 kScratchSize = 0x1000;
	constexpr u32 kCbResultOff = 0x000; // 20 bytes
	constexpr u32 kStatGetOff = 0x020;  // 1704 bytes
	constexpr u32 kStatSetOff = 0x6d0;  // 12 bytes
	constexpr u32 kFileGetOff = 0x6e0;  // 72 bytes
	constexpr u32 kFileSetOff = 0x730;  // 48 bytes
	constexpr u32 kStatGetSize = 1704;
	constexpr u32 kFileListEntrySize = 56;
	constexpr u32 kFileGetSize = 68;
	constexpr u32 kFileSetSize = 48;
	constexpr u32 kMaxCallbackIterations = 4096;

	const u32 scratch = alloc_user_memory(kScratchSize, 16);
	if (scratch == 0)
	{
		return kCellSaveDataErrorInternal;
	}
	auto bail = [&](u32 code) {
		free_user_memory(scratch);
		return code;
	};
	std::memset(s.mem.ptr(scratch), 0, kScratchSize);

	if (!s.mem.valid(set_buf_ea, 40))
	{
		return bail(kCellSaveDataErrorParam);
	}
	const u32 file_list_max = read_be_u32(s, set_buf_ea + 4);
	const u32 buf_size = read_be_u32(s, set_buf_ea + 32);
	const u32 buf_ea = read_be_u32(s, set_buf_ea + 36);

	std::string dir_path;
	if (!save_data_subpath(dir_name, {}, dir_path))
	{
		return bail(kCellSaveDataErrorParam);
	}

	auto collect_files = [&]() {
		struct Entry
		{
			std::string name;
			u64 size = 0;
		};
		std::vector<Entry> files;
		const std::string prefix = dir_path + "/";
		for (const KernelFsFile& f : fs_files_)
		{
			if (!f.alive || !path_starts_with_ci(f.path, prefix))
			{
				continue;
			}
			const std::string name = f.path.substr(prefix.size());
			if (name.empty() || name.find('/') != std::string::npos)
			{
				continue;
			}
			files.push_back({name, static_cast<u64>(f.data.size())});
		}
		std::sort(files.begin(), files.end(),
		          [](const Entry& a, const Entry& b) { return a.name < b.name; });
		return files;
	};

	std::vector<decltype(collect_files())::value_type> files = collect_files();
	const bool is_new = !save_data_directory_exists(dir_name);

	const u32 stat_get = scratch + kStatGetOff;
	std::memset(s.mem.ptr(stat_get), 0, kStatGetSize);
	write_be_u32(s, stat_get + 0, 40u * 1024u * 1024u - 256u);
	write_be_u32(s, stat_get + 4, is_new ? 1u : 0u);
	write_guest_string(s, stat_get + 32, 32, dir_name);
	write_be_u32(s, stat_get + 1620,
	             is_new ? 0u : save_data_size_kb(dir_name) + 35u);
	write_be_u32(s, stat_get + 1624, 35u);
	write_be_u32(s, stat_get + 1628, static_cast<u32>(files.size()));
	const u32 list_count =
	    std::min<u32>(file_list_max, static_cast<u32>(files.size()));
	write_be_u32(s, stat_get + 1632, list_count);
	if (list_count != 0 && buf_ea != 0 &&
	    buf_size >= list_count * kFileListEntrySize &&
	    s.mem.valid(buf_ea, list_count * kFileListEntrySize))
	{
		write_be_u32(s, stat_get + 1636, buf_ea);
		for (u32 i = 0; i < list_count; i++)
		{
			const u32 stat_ea = buf_ea + i * kFileListEntrySize;
			std::memset(s.mem.ptr(stat_ea), 0, kFileListEntrySize);
			write_be_u32(s, stat_ea + 0, 1u);
			write_be_u64(s, stat_ea + 8, files[i].size);
			write_guest_string(s, stat_ea + 40, 13, files[i].name);
		}
	}

	const u32 cb_result = scratch + kCbResultOff;
	const u32 stat_set = scratch + kStatSetOff;
	std::memset(s.mem.ptr(cb_result), 0, 20);
	write_be_u32(s, cb_result + 16, userdata);
	if (!run_guest_callback(s, func_stat, cb_result, stat_get, stat_set))
	{
		return bail(kCellSaveDataErrorInternal);
	}
	const s32 stat_res = static_cast<s32>(read_be_u32(s, cb_result));
	if (stat_res == 1)
	{
		return bail(kCellOk);
	}
	if (stat_res != 0)
	{
		return bail(kCellSaveDataErrorCbResult);
	}

	const u32 set_param_ea = read_be_u32(s, stat_set + 0);
	const u32 recreate_mode = read_be_u32(s, stat_set + 4);
	if (set_param_ea != 0)
	{
		if (!s.mem.valid(set_param_ea, 0x610))
		{
			return bail(kCellSaveDataErrorParam);
		}
		if (read_be_u32(s, set_param_ea + 1280) > 1 ||
		    read_be_u32(s, set_param_ea + 1284) > 11)
		{
			return bail(kCellSaveDataErrorParam);
		}
	}
	const u32 mode = recreate_mode & ~0x00010000u;
	if (mode > 3)
	{
		return bail(kCellSaveDataErrorParam);
	}
	if (mode >= 2)
	{
		if (set_param_ea == 0)
		{
			return bail(kCellSaveDataErrorParam);
		}
		save_data_delete(dir_name);
		files.clear();
	}

	const u32 file_get = scratch + kFileGetOff;
	const u32 file_set = scratch + kFileSetOff;
	for (u32 i = 0; i < kMaxCallbackIterations; i++)
	{
		std::memset(s.mem.ptr(cb_result), 0, 16);
		write_be_u32(s, cb_result + 16, userdata);
		std::memset(s.mem.ptr(file_get), 0, kFileGetSize);
		std::memset(s.mem.ptr(file_set), 0, kFileSetSize);
		if (!run_guest_callback(s, func_file, cb_result, file_get, file_set))
		{
			return bail(kCellSaveDataErrorInternal);
		}
		const s32 res = static_cast<s32>(read_be_u32(s, cb_result));
		const bool last = res == 1 || res == 2;
		if (res != 0 && !last)
		{
			switch (res)
			{
			case -1: return bail(kCellSaveDataErrorNoSpace);
			case -2: return bail(kCellSaveDataErrorFailure);
			case -3: return bail(kCellSaveDataErrorBroken);
			case -4: return bail(kCellSaveDataErrorNoData);
			default: return bail(kCellSaveDataErrorCbResult);
			}
		}

		const u32 op = read_be_u32(s, file_set + 0);
		const u32 file_name_ea = read_be_u32(s, file_set + 28);
		const u32 file_offset = read_be_u32(s, file_set + 32);
		const u32 file_size = read_be_u32(s, file_set + 36);
		const u32 file_buf_size = read_be_u32(s, file_set + 40);
		const u32 file_buf_ea = read_be_u32(s, file_set + 44);
		if (op > 3 || file_name_ea == 0)
		{
			return bail(kCellSaveDataErrorParam);
		}
		std::string file_name;
		if (!read_guest_cstr(s, file_name_ea, file_name) ||
		    !valid_save_data_name(file_name, false))
		{
			return bail(kCellSaveDataErrorParam);
		}
		if (file_size > file_buf_size)
		{
			return bail(kCellSaveDataErrorSizeOver);
		}
		if (file_size != 0 &&
		    (file_buf_ea == 0 || !s.mem.valid(file_buf_ea, file_size)))
		{
			return bail(kCellSaveDataErrorParam);
		}

		if (op == 0)
		{
			std::vector<u8> data;
			if (!save_data_read_file(dir_name, file_name, data) ||
			    file_offset > data.size())
			{
				return bail(kCellSaveDataErrorFailure);
			}
			const u64 available = data.size() - file_offset;
			const u32 n =
			    static_cast<u32>(std::min<u64>(file_size, available));
			if (n != 0)
			{
				std::memcpy(s.mem.ptr(file_buf_ea),
				            data.data() + file_offset, n);
			}
			write_be_u32(s, file_get + 0, n);
			if (last)
			{
				return bail(kCellOk);
			}
			continue;
		}
		if (op == 2)
		{
			std::vector<u8> data;
			if (!save_data_read_file(dir_name, file_name, data))
			{
				return bail(kCellSaveDataErrorFailure);
			}
			std::string path;
			if (!save_data_subpath(dir_name, file_name, path))
			{
				return bail(kCellSaveDataErrorParam);
			}
			for (KernelFsFile& f : fs_files_)
			{
				if (f.alive && f.path == path)
				{
					f.alive = false;
				}
			}
			auto same_path = [&](const auto& e) { return e.path == path; };
			storage_seed_.entries.erase(
			    std::remove_if(storage_seed_.entries.begin(),
			                   storage_seed_.entries.end(), same_path),
			    storage_seed_.entries.end());
			storage_seed_.files.erase(
			    std::remove_if(storage_seed_.files.begin(),
			                   storage_seed_.files.end(), same_path),
			    storage_seed_.files.end());
			write_be_u32(s, file_get + 0, 0u);
			if (last)
			{
				return bail(kCellOk);
			}
			continue;
		}

		std::vector<u8> data(file_size);
		if (file_size != 0)
		{
			std::memcpy(data.data(), s.mem.ptr(file_buf_ea), file_size);
		}
		std::vector<u8> existing;
		save_data_read_file(dir_name, file_name, existing);
		if (op == 1)
		{
			existing.resize(file_offset);
			existing.insert(existing.end(), data.begin(), data.end());
		}
		else
		{
			if (existing.size() < file_offset)
			{
				existing.resize(file_offset);
			}
			if (existing.size() < file_offset + file_size)
			{
				existing.resize(file_offset + file_size);
			}
			std::copy(data.begin(), data.end(),
			          existing.begin() + file_offset);
		}
		if (!save_data_write_file(dir_name, file_name, std::move(existing)))
		{
			return bail(kCellSaveDataErrorAccess);
		}
		write_be_u32(s, file_get + 0, file_size);
		if (last)
		{
			return bail(kCellOk);
		}
	}
	return bail(kCellSaveDataErrorFailure);
}

u32 PpuKernel::video_out_resolution_id() const
{
	return video_out_resolution_id_;
}

u32 PpuKernel::video_out_aspect() const
{
	return video_out_aspect_;
}

u32 PpuKernel::video_out_pitch() const
{
	return video_out_pitch_;
}

u32 PpuKernel::sysutil_callback(u32 slot) const
{
	return slot < 4 ? sysutil_callbacks_[slot] : 0;
}

u32 PpuKernel::sysutil_callback_userdata(u32 slot) const
{
	return slot < 4 ? sysutil_userdata_[slot] : 0;
}

u64 PpuKernel::sysutil_callback_read_count() const
{
	return sysutil_callback_read_count_;
}

std::size_t PpuKernel::sysutil_pending_callback_count() const
{
	return sysutil_pending_callbacks_.size();
}

std::vector<u64> PpuKernel::sysutil_pending_statuses() const
{
	std::vector<u64> statuses;
	statuses.reserve(sysutil_pending_callbacks_.size());
	for (const SysutilCallbackCall& call : sysutil_pending_callbacks_)
		statuses.push_back(call.status);
	return statuses;
}

u32 PpuKernel::sys_lwmutex_create_prx(ppu::PpuState& s, u32 lwmutex_ea, u32 attr_ea)
{
	// sys_lwmutex_create(lwmutex, attr) in RPCS3
	// (Emu/Cell/Modules/sys_lwmutex_.cpp): validate recursive/protocol, call
	// _sys_lwmutex_create with has_name = 0x80000001 (name honored), then fill
	// the guest control block. The reference writes through `sleep_queue` and
	// leaves `pad` untouched.
	if (lwmutex_ea == 0 || attr_ea == 0 ||
	    !s.mem.valid(lwmutex_ea, 0x14) || !s.mem.valid(attr_ea, 0x10))
	{
		return kCellEfault;
	}
	const u32 protocol = read_be_u32(s, attr_ea + 0);
	const u32 recursive = read_be_u32(s, attr_ea + 4);
	if (recursive != kSyncRecursive && recursive != kSyncNotRecursive)
	{
		return kCellEinval;
	}
	if (protocol != kSyncProtocolFifo && protocol != kSyncProtocolRetry &&
	    protocol != kSyncProtocolPriority)
	{
		return kCellEinval;
	}
	const u64 name = read_be_u64(s, attr_ea + 8);

	KernelLwmutex m;
	m.alive = true;
	m.id = next_sync_id_++;
	m.protocol = protocol;
	m.recursive = recursive;
	m.name = name;
	m.control_ea = lwmutex_ea;
	write_be_u32(s, lwmutex_ea + 0x00, 0xFFFFFFFFu); // owner = lwmutex_free
	write_be_u32(s, lwmutex_ea + 0x04, 0u);          // waiter
	write_be_u32(s, lwmutex_ea + 0x08, recursive | protocol);
	write_be_u32(s, lwmutex_ea + 0x0C, 0u);          // recursive_count
	write_be_u32(s, lwmutex_ea + 0x10, m.id);        // sleep_queue
	lwmutexes_.push_back(std::move(m));
	return kCellOk;
}

u32 PpuKernel::sys_lwmutex_lock_prx(ppu::PpuState& s, u32 lwmutex_ea, u64)
{
	if (lwmutex_ea == 0 || !s.mem.valid(lwmutex_ea, 0x14))
	{
		return kCellEfault;
	}
	const s32 i = find_lwmutex(read_be_u32(s, lwmutex_ea + 0x10));
	if (i < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (m.owner == static_cast<s32>(current_))
	{
		// RPCS3 sys_lwmutex_lock fast path: recursive locks succeed, a
		// non-recursive relock is EDEADLK, and depth overflow is EKRESOURCE.
		if (m.recursive != kSyncRecursive)
		{
			return kCellEdeadlk;
		}
		if (m.recursive_count == 0xffffffffu)
		{
			return kCellEkresource;
		}
		++m.recursive_count;
		lwmutex_guest_update(s, m, current_thread_id());
		return kCellOk;
	}
	if (m.owner == kLwmutexNoOwner && m.waiters.empty())
	{
		m.owner = static_cast<s32>(current_);
		m.recursive_count = 0;
		const u32 result = m.ebusy_pending ? kCellEbusy : kCellOk;
		m.ebusy_pending = false;
		lwmutex_guest_update(s, m, current_thread_id());
		return result;
	}
	if (threads_.empty() || current_ >= threads_.size())
	{
		// Bare-kernel import calls have no scheduler to park on.
		return kCellEbusy;
	}
	m.waiters.push_back(LwmutexWaiter{current_, false});
	threads_[current_].resume_no_advance = true;
	s.blocked = true;
	return kCellOk;
}

u32 PpuKernel::sys_lwmutex_trylock_prx(ppu::PpuState& s, u32 lwmutex_ea)
{
	if (lwmutex_ea == 0 || !s.mem.valid(lwmutex_ea, 0x14))
	{
		return kCellEfault;
	}
	const s32 i = find_lwmutex(read_be_u32(s, lwmutex_ea + 0x10));
	if (i < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (m.owner == static_cast<s32>(current_))
	{
		if (m.recursive != kSyncRecursive)
		{
			return kCellEdeadlk;
		}
		if (m.recursive_count == 0xffffffffu)
		{
			return kCellEkresource;
		}
		++m.recursive_count;
		lwmutex_guest_update(s, m, current_thread_id());
		return kCellOk;
	}
	if (m.owner != kLwmutexNoOwner || !m.waiters.empty() || m.ebusy_pending)
	{
		return kCellEbusy;
	}
	m.owner = static_cast<s32>(current_);
	m.recursive_count = 0;
	lwmutex_guest_update(s, m, current_thread_id());
	return kCellOk;
}

u32 PpuKernel::sys_lwmutex_unlock_prx(ppu::PpuState& s, u32 lwmutex_ea)
{
	if (lwmutex_ea == 0 || !s.mem.valid(lwmutex_ea, 0x14))
	{
		return kCellEfault;
	}
	const s32 i = find_lwmutex(read_be_u32(s, lwmutex_ea + 0x10));
	if (i < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (m.owner != static_cast<s32>(current_))
	{
		return kCellEperm;
	}
	if (m.recursive_count != 0)
	{
		--m.recursive_count;
		lwmutex_guest_update(s, m, current_thread_id());
		return kCellOk;
	}
	if (!m.waiters.empty())
	{
		const LwmutexWaiter next = m.waiters.front();
		m.waiters.erase(m.waiters.begin());
		m.owner = static_cast<s32>(next.thread);
		m.recursive_count = 0;
		lwmutex_guest_update(s, m, threads_[next.thread].id);
		wake_thread(next.thread);
		if (next.ebusy)
		{
			threads_[next.thread].ctx.gpr[3] = kCellEbusy;
		}
		return kCellOk;
	}
	m.owner = kLwmutexNoOwner;
	m.recursive_count = 0;
	m.ebusy_pending = false;
	lwmutex_guest_update(s, m, 0xFFFFFFFFu);
	return kCellOk;
}

u32 PpuKernel::sys_lwmutex_destroy_prx(ppu::PpuState& s, u32 lwmutex_ea)
{
	if (lwmutex_ea == 0 || !s.mem.valid(lwmutex_ea, 0x14))
	{
		return kCellEfault;
	}
	const s32 i = find_lwmutex(read_be_u32(s, lwmutex_ea + 0x10));
	if (i < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(i)];
	if (!m.waiters.empty())
	{
		return kCellEbusy;
	}
	m.alive = false;
	return kCellOk;
}

u32 PpuKernel::sys_lwcond_create_prx(ppu::PpuState& s, u32 lwcond_ea,
                                     u32 lwmutex_ea, u32 attr_ea)
{
	if (lwcond_ea == 0 || lwmutex_ea == 0 || attr_ea == 0 ||
	    !s.mem.valid(lwcond_ea, 8) || !s.mem.valid(lwmutex_ea, 0x14) ||
	    !s.mem.valid(attr_ea, 8))
	{
		return kCellEfault;
	}
	const u32 lwmutex_id = read_be_u32(s, lwmutex_ea + 0x10);
	if (find_lwmutex(lwmutex_id) < 0)
	{
		return kCellEsrch;
	}

	KernelLwcond c;
	c.alive = true;
	c.id = next_sync_id_++;
	c.lwmutex_id = lwmutex_id;
	write_be_u32(s, lwcond_ea + 0, lwmutex_ea);
	write_be_u32(s, lwcond_ea + 4, c.id);
	lwconds_.push_back(std::move(c));
	return kCellOk;
}

u32 PpuKernel::sys_lwcond_destroy_prx(ppu::PpuState& s, u32 lwcond_ea)
{
	if (lwcond_ea == 0 || !s.mem.valid(lwcond_ea, 8))
	{
		return kCellEfault;
	}
	const s32 i = find_lwcond(read_be_u32(s, lwcond_ea + 4));
	if (i < 0)
	{
		return kCellEsrch;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(i)];
	if (!c.waiters.empty())
	{
		return kCellEbusy;
	}
	c.alive = false;
	write_be_u32(s, lwcond_ea + 4, 0xfffffffeu); // lwmutex_dead
	return kCellOk;
}

u32 PpuKernel::sys_lwcond_wait_prx(ppu::PpuState& s, u32 lwcond_ea, u64)
{
	if (lwcond_ea == 0 || !s.mem.valid(lwcond_ea, 8))
	{
		return kCellEfault;
	}
	const s32 ci = find_lwcond(read_be_u32(s, lwcond_ea + 4));
	if (ci < 0)
	{
		return kCellEsrch;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(ci)];
	const s32 mi = find_lwmutex(c.lwmutex_id);
	if (mi < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(mi)];
	if (m.owner != static_cast<s32>(current_))
	{
		return kCellEperm;
	}

	// Park on the cond first, then release the paired lwmutex exactly like the
	// syscall variant: hand it to its own FIFO head or mark it free.
	c.waiters.push_back(current_);
	if (!m.waiters.empty())
	{
		const u32 w = m.waiters.front().thread;
		m.waiters.erase(m.waiters.begin());
		m.owner = static_cast<s32>(w);
		wake_thread(w);
	}
	else
	{
		m.owner = kLwmutexNoOwner;
	}
	m.ebusy_pending = false;

	// Stop this quantum. `nia` already points past the import stub, so a later
	// wake must not advance it again.
	threads_[current_].resume_no_advance = true;
	s.blocked = true;
	return kCellOk;
}

u32 PpuKernel::sys_lwcond_signal_prx(ppu::PpuState& s, u32 lwcond_ea)
{
	if (lwcond_ea == 0 || !s.mem.valid(lwcond_ea, 8))
	{
		return kCellEfault;
	}
	const s32 ci = find_lwcond(read_be_u32(s, lwcond_ea + 4));
	if (ci < 0)
	{
		return kCellEsrch;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(ci)];
	if (c.waiters.empty())
	{
		return kCellOk;
	}
	const s32 mi = find_lwmutex(c.lwmutex_id);
	if (mi < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(mi)];

	const u32 w = c.waiters.front();
	c.waiters.erase(c.waiters.begin());
	if (m.owner == kLwmutexNoOwner && m.waiters.empty())
	{
		m.owner = static_cast<s32>(w);
		wake_thread(w);
	}
	else
	{
		m.waiters.push_back(LwmutexWaiter{w, false});
	}
	return kCellOk;
}

u32 PpuKernel::sys_lwcond_signal_all_prx(ppu::PpuState& s, u32 lwcond_ea)
{
	if (lwcond_ea == 0 || !s.mem.valid(lwcond_ea, 8))
	{
		return kCellEfault;
	}
	const s32 ci = find_lwcond(read_be_u32(s, lwcond_ea + 4));
	if (ci < 0)
	{
		return kCellEsrch;
	}
	KernelLwcond& c = lwconds_[static_cast<std::size_t>(ci)];
	if (c.waiters.empty())
	{
		return kCellOk;
	}
	const s32 mi = find_lwmutex(c.lwmutex_id);
	if (mi < 0)
	{
		return kCellEsrch;
	}
	KernelLwmutex& m = lwmutexes_[static_cast<std::size_t>(mi)];

	for (const u32 w : c.waiters)
	{
		if (m.owner == kLwmutexNoOwner && m.waiters.empty())
		{
			m.owner = static_cast<s32>(w);
			wake_thread(w);
		}
		else
		{
			m.waiters.push_back(LwmutexWaiter{w, false});
		}
	}
	c.waiters.clear();
	return kCellOk;
}

} // namespace cellforge::kernel
