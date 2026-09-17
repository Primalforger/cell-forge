#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string_view>

namespace cellforge::ppu {
struct PpuState;
}

namespace cellforge::kernel {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;

// LV2 syscall numbers surfaced by this milestone (kernel library scaffold).
// Numbers follow the LV2 kernel table (see PS3HEN `lv2/include/lv2/syscall.h`).
enum SyscallId : u32
{
	kSysProcessGetpid             = 1,
	kSysProcessExit               = 3,
	kSysTimeGetCurrentTime        = 145,
	kSysTimeGetTimebaseFrequency  = 147,
	kSysTtyRead                   = 402,
	kSysTtyWrite                  = 403,
};

// Cell PPE timebase frequency (79.8 MHz), constant on all PS3 hardware.
constexpr u64 kTimebaseFrequency = 79'800'000ull;

// LV2 error codes (RPCS3 `Emu/Cell/ErrorCodes.h`, CellError enum).
constexpr u32 kCellOk      = 0x00000000;
constexpr u32 kCellEnosys  = 0x80010003; // feature not implemented
constexpr u32 kCellEfault  = 0x8001000d; // invalid memory access

// What happens to the calling thread after a syscall handler runs.
enum class DispatchResult
{
	Continue,   // syscall completed; thread resumes at `nia + 4`
	ExitThread, // sys_process_exit: thread terminates, exit code recorded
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

// Summary of a kernel-driven PPU run (wraps ppu::PpuRunResult).
struct KernelRunResult
{
	bool halted = false;             // thread halted (trap, no syscall at stop)
	bool exited = false;             // process exited via sys_process_exit
	bool unhandled_syscall = false;  // Halted on unknown/unimplemented syscall
	bool illegal = false;
	bool step_limit = false;
	u32 syscall_id = 0;              // syscall id last attempted
	s32 exit_code = 0;               // sys_process_exit status
	u64 steps = 0;
};

// Registry entries (reused by `PpuKernel::lookup`); sorted ascending by id.
// Kept in the kernel namespace so tests can validate the table itself.
const SyscallEntry* syscall_table();
std::size_t syscall_table_size();
const SyscallEntry* syscall_lookup(u32 id);

// Thin LV2 service layer for the reference PPU: owns the syscall registry and
// the interpreter-driven loop that services `sc` and resumes the thread.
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

	// Runs `state` like `ppu::ppu_run` but services SC: each handled syscall
	// resumes the thread (nia += 4, halted cleared) until the process exits,
	// the thread halts/faults, or `max_steps` instructions execute.
	KernelRunResult run(ppu::PpuState& state, u64 max_steps = 1ull << 22);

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
	u32 pid_;
	s32 exit_code_;
	NowFn clock_;
	std::ostream* console_;
};

} // namespace cellforge::kernel