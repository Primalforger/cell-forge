#pragma once

#include "../ppu/state.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace cellforge::memory {
class MemorySpace;
}

namespace cellforge::kernel {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// LV2 syscall numbers surfaced by this milestone (kernel library scaffold).
// Numbers follow the LV2 kernel table (see PS3HEN `lv2/include/lv2/syscall.h`).
enum SyscallId : u32
{
	kSysProcessGetpid             = 1,
	kSysProcessExit               = 3,
	kSysPpuThreadCreate           = 41,
	kSysPpuThreadExit             = 42,
	kSysPpuThreadYield            = 43,
	kSysPpuThreadJoin             = 44,
	kSysPpuThreadDetach           = 45,
	kSysTimeGetCurrentTime        = 145,
	kSysTimeGetTimebaseFrequency  = 147,
	kSysTtyRead                   = 402,
	kSysTtyWrite                  = 403,
};

// Cell PPE timebase frequency (79.8 MHz), constant on all PS3 hardware.
constexpr u64 kTimebaseFrequency = 79'800'000ull;

// LV2 error codes (RPCS3 `Emu/Cell/ErrorCodes.h`, CellError enum).
constexpr u32 kCellOk       = 0x00000000;
constexpr u32 kCellEinval   = 0x80010002; // invalid argument
constexpr u32 kCellEnosys   = 0x80010003; // feature not implemented
constexpr u32 kCellEsrch    = 0x80010005; // no such thread/object
constexpr u32 kCellEdeadlk  = 0x80010008; // join would deadlock
constexpr u32 kCellEnomem   = 0x8001000c; // out of memory / stack space
constexpr u32 kCellEfault   = 0x8001000d; // invalid memory access

// sys_ppu_thread_create parameters (PS3HEN `lv2/include/lv2/sys_ppu_thread.h`).
constexpr u32 kThreadJoinable        = 0x10000000; // flag: created thread is joinable
constexpr u32 kThreadPriorityMin     = 0;
constexpr u32 kThreadPriorityMax     = 3071;
constexpr u32 kDefaultThreadPriority = 100; // primary (root) thread priority
constexpr u32 kMinStackSize          = 0x1000; // 4 KiB guest stack minimum

// Guest stack region: a dedicated 16 MiB window at the top of main RAM,
// allocated downward (high addresses first) by sys_ppu_thread_create so
// user code below it is never clobbered.
constexpr u32 kStackRegionStart = 0x0F000000u;
constexpr u32 kStackRegionEnd   = 0x10000000u; // == main RAM size

// What happens to the calling thread after a syscall handler runs.
enum class DispatchResult
{
	Continue,    // syscall completed; thread resumes at `nia + 4`
	ThreadYield, // sys_ppu_thread_yield: resume at `nia + 4`, rotated in FIFO
	ThreadExit,  // sys_ppu_thread_exit (non-primary): thread leaves ready set
	Blocked,     // thread blocked in a join; do not resume it yet
	ProcessExit, // process terminating (sys_process_exit / primary exit)
};

// Outcome of a single syscall dispatch.
struct DispatchOutcome
{
	bool handled = false;                       // syscall known AND implemented
	DispatchResult result = DispatchResult::Continue;
};

// Clock source; `sys_time_get_current_time` out-params (host wall clock).
using NowFn = void (*)(u64& sec, u64& nsec);

// One registered LV2 syscall (registry scaffold entry).
struct SyscallEntry
{
	u32 id;
	std::string_view name;
	u8 nargs;            // arguments consumed from r3..r10
	bool implemented;
	std::string_view note;
};

// One virtual PPU thread under the kernel scheduler. Each thread owns its own
// `ppu::PpuState` (register/control image) so the shared interpreter/JIT has an
// identical context to run; all threads share one `memory::MemorySpace`.
struct PpuVirtualThread
{
	explicit PpuVirtualThread(memory::MemorySpace& mem)
		: ctx(mem)
	{
	}

	ppu::PpuState ctx;

	u32 id = 0;
	u32 priority = kDefaultThreadPriority;
	std::array<char, 32> name{};
	u64 stack_base = 0;
	u64 stack_size = 0;
	bool joinable = false; // created with kThreadJoinable (+ not detached)
	bool primary = false;  // root thread created by the process loader
	bool exited = false;
	s64 exit_value = 0;

	// Blocking-join state (while `join_active`): the id being waited on and the
	// guest out-pointer that receives that thread's exit value.
	bool join_active = false;
	u32 join_target = 0;
	u32 join_value_ea = 0;
};

// Summary of a kernel-driven PPU run (wraps ppu::PpuRunResult).
struct KernelRunResult
{
	bool halted = false;             // thread halted (trap, no syscall at stop)
	bool exited = false;             // process exited via process_/thread exit
	bool deadlock = false;           // no runnable thread remains (all blocked)
	bool unhandled_syscall = false;  // Halted on unknown/unimplemented syscall
	bool illegal = false;
	bool step_limit = false;
	u32 syscall_id = 0;              // syscall id last attempted
	s32 exit_code = 0;               // process exit status
	u64 steps = 0;
};

// Registry entries (reused by `PpuKernel::lookup`); sorted ascending by id.
// Kept in the kernel namespace so tests can validate the table itself.
const SyscallEntry* syscall_table();
std::size_t syscall_table_size();
const SyscallEntry* syscall_lookup(u32 id);

// Thin LV2 service layer for the reference PPU: owns the syscall registry and
// the interpreter-driven loop that services `sc` and resumes the thread.
//
// Since slice B the run loop is a deterministic cooperative scheduler over
// virtual PPU threads: strict priority picks (lower = higher priority), FIFO
// rotation among equal priorities, bounded per-thread quanta, and blocking
// joins. No host threads are used.
class PpuKernel
{
public:
	PpuKernel();

	// Registry: one `SyscallEntry` per known LV2 syscall, sorted ascending by
	// id (binary-searched). Returns nullptr for unknown ids.
	const SyscallEntry* lookup(u32 id) const;

	// Dispatches `state.syscall` (from r11 at the SC) against the registry,
	// running the handler with the syscall ABI args in r3..r10 and the return
	// value in r3. Never advances nia or touches `halted`: the caller (the run
	// loop / tests) is responsible for that.
	DispatchOutcome dispatch(ppu::PpuState& state);

	// Runs `state` like `ppu::ppu_run` but services SC and schedules virtual
	// threads. Each serviced syscall resumes a thread until the process exits,
	// the thread blocks/terminates, a thread faults, a deadlock is detected,
	// or `max_steps` instructions execute. On return `state` holds the primary
	// thread's final register context.
	KernelRunResult run(ppu::PpuState& state, u64 max_steps = 1ull << 22);

	// Thread scheduler config / introspection (tests and tools).
	void set_quantum(u64 steps);
	u64 quantum() const;
	std::size_t thread_count() const;
	const PpuVirtualThread& thread_at(std::size_t i) const;

	// Process state backing sys_process_getpid / sys_process_exit.
	u32 pid() const;
	void set_pid(u32 pid);
	s32 exit_code() const;
	void set_exit_code(s32 code);

	// Clock used by sys_time_get_current_time (defaults to the host clock).
	void set_clock(NowFn fn);
	NowFn clock() const;

	// Byte sink for sys_tty_write (defaults to host stderr, like real LV2).
	void set_console(std::ostream* out);
	std::ostream* console() const;

private:
	DispatchResult handle_ppu_thread_create(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_exit(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_yield(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_join(ppu::PpuState& s);
	DispatchResult handle_ppu_thread_detach(ppu::PpuState& s);

	s32 find_thread(u32 id) const;   // index into `threads_`, or -1
	void complete_joins(u32 exited_idx); // resume joiners of an exited thread
	u32 pick_next_ready();           // min priority, FIFO within a priority
	void rotate_current();           // running thread to the back of ready_
	void remove_current_from_ready();

	u32 pid_;
	s32 exit_code_;
	NowFn clock_;
	std::ostream* console_;

	// ---- virtual-thread scheduler (deterministic, cooperative) ----
	std::vector<PpuVirtualThread> threads_;
	std::vector<u32> ready_;              // FIFO queue of runnable thread indices
	u32 current_ = 0;                     // `threads_` index being run
	u32 next_tid_ = 0;                    // id for the next created thread
	u64 stack_cur_ = kStackRegionEnd;     // next free stack byte (grows down)
	u64 quantum_ = 4096;                  // guest instructions per thread slice
};

} // namespace cellforge::kernel