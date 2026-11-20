#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace cellforge::device {
class DeviceRegistry;
} // namespace cellforge::device

namespace cellforge::ppu {

struct PpuState;

// One entry of the far-jump table: a guest address the PPU must intercept, and
// the module export that address stands for.
//
// This mirrors the part of RPCS3's `ppu_far_jumps_t::all_info_t`
// (`Emu/Cell/PPUThread.cpp:881-887`) that is observable from guest code. The
// reference record also carries `link`, `with_toc` and a host `func` pointer;
// none of those are kept here, and the reason is worth stating because it looks
// like an omission:
//
//  - `with_toc` and `link` are *forced* true for any far jump that names a
//    module (`:1137-1147`, "Always use function descriptor for exported
//    functions"), so they cannot vary.
//  - the function-descriptor path then turns `link` back off (`:913`,
//    "We modify LR to custom values here") and instead installs a return
//    trampoline, so LR is never written for an export either.
//  - `func` is a host address for a JIT-compiled stub. There is no stub here:
//    the call is executed in place, so there is nothing to point at.
//
// A far jump with an *empty* module name is a different feature -- a jump to
// patched guest code, not to a host export -- and is not modelled here.
struct FarJump
{
    // The FNID, never an address. The reference is explicit that this field
    // carries an id for exports and "must not be changed" (`:1099`).
    std::uint32_t fnid = 0;
    std::string module_name;

    // `.sceStub.text` entries are called with `bl`, so their return address is
    // in LR and the four bytes after the stub are not the continuation. Export
    // stubs synthesized by the reference instead resume at `entry + 4`; this
    // flag selects the former for a loaded image's import stubs.
    bool return_via_lr = false;
};

// Why `FarJumpTable::call` did what it did.
enum class ExportCallResult
{
    // No far jump is registered at the current address. Not an error: this is
    // how the interpreter learns that an address is ordinary guest code, and it
    // is the common case by far.
    not_a_far_jump,

    // The call went through. The result is in r3 and `nia` is past the stub.
    dispatched,

    // The handler parked the calling thread (for example on an lwcond). The
    // result is in r3 and `nia` is at the resume point; the driver must stop
    // the quantum and wait for another thread to wake this one.
    blocked,

    // The far jump names a module or an FNID the registry does not have. The
    // reference makes this fatal too -- `ppu_get_exported_func_addr` returns 0
    // and `ppu_far_jump` then throws "PPU far jump failed!" after
    // `vm::check_addr` fails (`:1086-1089`) -- so this reports an error rather
    // than deciding whether one is.
    unresolved_export,
};

// The set of guest addresses that stand for a host module export.
//
// RPCS3 installs a real decoder entry at each address
// (`ppu_register_function_at`, `PPUThread.cpp:1154`) and fires
// `ppu_far_jump` when the guest branches there. This table is consulted at the
// top of the step instead, which is the same interception with none of the
// function-registration machinery, and leaves the JIT untouched.
//
// The registry is fixed at construction. It is a reference rather than a
// parameter because a stub address only means something relative to one set of
// modules, and holding both halves here makes a mismatched pair unrepresentable
// rather than a bug to catch later.
class FarJumpTable
{
public:
    explicit FarJumpTable(const device::DeviceRegistry& registry) : registry_(registry) {}

    // Non-copyable, and the copy is deleted rather than defaulted for the same
    // reason `DeviceRegistry` owns its modules by `unique_ptr`: the alternative
    // is two objects disagreeing about who owns what.
    FarJumpTable(const FarJumpTable&) = delete;
    FarJumpTable& operator=(const FarJumpTable&) = delete;
    FarJumpTable(FarJumpTable&&) = delete;
    FarJumpTable& operator=(FarJumpTable&&) = delete;

    // Registers `entry` as a stand-in for `(module_name, fnid)`, the export
    // form of `ppu_form_branch_to_code` (`:1094`).
    //
    // The entry is forced 4-byte aligned (`:1097`, "Force align entry and
    // target") because the PPU cannot fetch an unaligned word. Re-registering an
    // address overwrites it, which is what `add_value` does to its map.
    void add_export(std::uint32_t entry, std::string_view module_name, std::uint32_t fnid);

    // Registers an import stub from a loaded PPU image. Semantically the same
    // `(module, fnid)` lookup as `add_export`, but a dispatched call returns to
    // LR instead of falling through to `entry + 4`, because the stub was
    // reached with a link branch and its body was never executed.
    void add_import_stub(std::uint32_t entry, std::string_view module_name, std::uint32_t fnid);

    // `ppu_remove_hle_instructions` (`:1174`) drops every far jump in the
    // half-open range `[entry, entry + size)`.
    void remove(std::uint32_t entry, std::size_t size);

    const FarJump* find(std::uint32_t entry) const;
    std::size_t size() const
    {
        return jumps_.size();
    }
    bool empty() const
    {
        return jumps_.empty();
    }

    // Performs the export call for a far jump at `state.nia`, if there is one.
    //
    // The observable contract, and the whole of it:
    //
    //  - arguments come from r3-r10, matching `BIND_FUNC`'s
    //    `memcpy(syscall_args, gpr + 3, ...)` (`PPUFunction.h`) and the
    //    eight `CallArgs` slots;
    //  - the handler's return value lands in r3, as `bind_result::put_result`
    //    does with `gpr[3] = ppu_gpr_cast(result)` (`PPUFunction.h:122`), which
    //    zero-extends a 32-bit result;
    //  - execution resumes at the instruction *after* the stub, `entry + 4`,
    //    except for an import stub registered by `add_import_stub`, which
    //    resumes at LR. The reference reaches the export case the long way
    //    round -- `ppu_far_jump` moves `cia` to the host entry and `BIND_FUNC`
    //    does `cia += 4` -- but the net position is the same, and a caller
    //    stepping the interpreter must not advance a second time;
    //  - **LR and R2 are left alone.** The reference does write both, then puts
    //    them back: it saves `lr` and `gpr[2]` into a per-thread stack and sets
    //    them to a return trampoline and `opd.rtoc` respectively (`:915-926`),
    //    and `ppu_return_from_far_jump` restores them before advancing `cia`
    //    (`:859-874`). Since there is no host stub and no rTOC here, `rtoc` is
    //    zero and the round trip is the identity -- so the faithful net effect is
    //    that a call is transparent to both registers. This is the one place a
    //    real LLE stub would need revisiting.
    //
    // `now_ms` is forwarded to the handler through `CallContext`; see
    // `call_at` for why it is a parameter and not a clock read.
    ExportCallResult call(PpuState& state, std::uint64_t now_ms) const;

    // `call` for an explicit entry, which is what the tests exercise and what a
    // caller resolving a branch target up front would use.
    ExportCallResult call_at(std::uint32_t entry, PpuState& state, std::uint64_t now_ms) const;

private:
    void add_entry(std::uint32_t entry, std::string_view module_name, std::uint32_t fnid,
                   bool return_via_lr);

    const device::DeviceRegistry& registry_;
    std::unordered_map<std::uint32_t, FarJump> jumps_;
};

} // namespace cellforge::ppu
