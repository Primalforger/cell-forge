#include "kernel.h"

#include "../memory/memory_space.h"
#include "../ppu/interpreter.h"
#include "../ppu/state.h"

#include <algorithm>
#include <chrono>
#include <iostream>

namespace cellforge::kernel {

namespace {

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

// ---- syscall handlers (LV2 semantics; return value in gpr[3]) -------------

DispatchResult syscall_process_getpid(PpuKernel& k, ppu::PpuState& s)
{
	// sys_process_getpid() -> pid. RPCS3 returns 1 for self; our pid is
	// configurable via PpuKernel::set_pid.
	s.gpr[3] = k.pid();
	return DispatchResult::Continue;
}

DispatchResult syscall_process_exit(PpuKernel& k, ppu::PpuState& s)
{
	// _sys_process_exit(status): terminates the process; r3 holds the status.
	k.set_exit_code(static_cast<s32>(static_cast<u32>(s.gpr[3])));
	return DispatchResult::ExitThread;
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

// ---- LV2 syscall registry -------------------------------------------------

// Entries are sorted ascending by id. Unimplemented entries are registered for
// scaffolding (so programs fail with a clear `unhandled syscall N (name)`
// signal instead of "unknown syscall") and grow per milestone.
const SyscallEntry kSyscallTable[] = {
	{1, "sys_process_getpid", 0, true, "returns the caller process id"},
	{2, "sys_process_wait_for_child", 2, false, "waits for a spawned child process"},
	{3, "sys_process_exit", 1, true, "terminates the process with a status code"},
	{4, "sys_process_get_status", 1, false, "queries process status"},
	{12, "sys_process_get_number_of_object", 2, false, "counts objects of a given type"},
	{13, "sys_process_get_id", 4, false, "lists object ids of a given type"},
	{18, "sys_process_getppid", 0, false, "returns the parent process id"},
	{25, "sys_process_get_sdk_version", 2, false, "queries the SDK version"},
	{41, "sys_ppu_thread_create", 8, false, "creates a thread"},
	{42, "sys_ppu_thread_exit", 1, false, "exits the current thread"},
	{43, "sys_ppu_thread_yield", 0, false, "yields the current thread"},
	{44, "sys_ppu_thread_join", 3, false, "waits for a thread to exit"},
	{45, "sys_ppu_thread_detach", 1, false, "detaches a thread"},
	{47, "sys_ppu_thread_set_priority", 2, false, "sets thread priority"},
	{48, "sys_ppu_thread_get_priority", 2, false, "queries thread priority"},
	{49, "sys_ppu_thread_get_stack_information", 2, false, "queries thread stack info"},
	{70, "sys_timer_create", 3, false, "creates a timer object"},
	{82, "sys_event_flag_create", 5, false, "creates an event flag"},
	{90, "sys_semaphore_create", 4, false, "creates a semaphore"},
	{100, "sys_mutex_create", 4, false, "creates a mutex"},
	{105, "sys_cond_create", 5, false, "creates a condition variable"},
	{120, "sys_rwlock_create", 3, false, "creates a read-write lock"},
	{128, "sys_event_queue_create", 5, false, "creates an event queue"},
	{134, "sys_event_port_create", 4, false, "creates an event port"},
	{141, "sys_timer_usleep", 1, false, "sleeps for microseconds"},
	{142, "sys_timer_sleep", 1, false, "sleeps for seconds"},
	{145, "sys_time_get_current_time", 2, true, "writes sec/nsec since the Cell epoch"},
	{147, "sys_time_get_timebase_frequency", 0, true, "returns the PPE timebase frequency (79.8 MHz)"},
	{324, "sys_memory_container_create", 3, false, "creates a memory container"},
	{348, "sys_memory_allocate", 2, false, "allocates main memory"},
	{349, "sys_memory_free", 1, false, "frees main memory"},
	{352, "sys_memory_get_user_memory_size", 2, false, "queries user memory totals"},
	{398, "sys_console_write", 4, false, "writes a diagnostic message to the console"},
	{402, "sys_tty_read", 4, true, "reads from the TTY (no input available)"},
	{403, "sys_tty_write", 4, true, "writes to the TTY (host stderr)"},
	{480, "sys_prx_load_module", 3, false, "loads a PRX module"},
	{801, "sys_fs_open", 4, false, "opens a filesystem object"},
	{802, "sys_fs_read", 5, false, "reads bytes from a file descriptor"},
	{803, "sys_fs_write", 5, false, "writes bytes to a file descriptor"},
	{804, "sys_fs_close", 1, false, "closes a file descriptor"},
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

	switch (id)
	{
	case kSysProcessGetpid:            syscall_process_getpid(*this, state); break;
	case kSysProcessExit:              syscall_process_exit(*this, state); break;
	case kSysTimeGetCurrentTime:       syscall_time_get_current_time(*this, state); break;
	case kSysTimeGetTimebaseFrequency: syscall_time_get_timebase_frequency(*this, state); break;
	case kSysTtyRead:                  syscall_tty_read(*this, state); break;
	case kSysTtyWrite:                 syscall_tty_write(*this, state); break;
	default:                           return {};
	}

	const DispatchResult result = (id == kSysProcessExit) ? DispatchResult::ExitThread : DispatchResult::Continue;
	return {true, result};
}

KernelRunResult PpuKernel::run(ppu::PpuState& state, u64 max_steps)
{
	KernelRunResult total;
	while (total.steps < max_steps)
	{
		ppu::PpuRunResult part = ppu::ppu_run(state, max_steps - total.steps);
		total.steps += part.steps;
		total.illegal = part.illegal;
		if (part.illegal)
		{
			total.halted = true;
			break;
		}
		if (part.step_limit)
		{
			total.step_limit = true;
			break;
		}
		if (!part.halted || state.syscall == 0 || state.trap)
		{
			// Thread stopped on its own or via a trap: not a serviced syscall.
			total.halted = true;
			break;
		}

		total.syscall_id = static_cast<u32>(state.syscall);
		const DispatchOutcome out = dispatch(state);
		if (!out.handled)
		{
			total.unhandled_syscall = true;
			total.halted = true;
			break;
		}
		state.syscall = 0;

		if (out.result == DispatchResult::ExitThread)
		{
			total.exited = true;
			total.exit_code = exit_code_;
			break;
		}

		// Resume after the serviced `sc`: nia still points at the sc word.
		state.nia += 4;
		state.halted = false;
	}
	if (total.steps >= max_steps && !total.exited && !total.halted && !total.unhandled_syscall)
	{
		total.step_limit = true;
	}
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

s32 PpuKernel::exit_code() const
{
	return exit_code_;
}

void PpuKernel::set_exit_code(s32 code)
{
	exit_code_ = code;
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

} // namespace cellforge::kernel