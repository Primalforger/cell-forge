#include "far_jump.h"

#include "../device/device_registry.h"
#include "../device/guest_memory.h"
#include "state.h"

#include <bit>

namespace cellforge::ppu {

void FarJumpTable::add_export(std::uint32_t entry, std::string_view module_name, std::uint32_t fnid)
{
	add_entry(entry, module_name, fnid, false);
}

void FarJumpTable::add_import_stub(std::uint32_t entry, std::string_view module_name,
                                   std::uint32_t fnid)
{
	add_entry(entry, module_name, fnid, true);
}

void FarJumpTable::add_entry(std::uint32_t entry, std::string_view module_name,
                             std::uint32_t fnid, bool return_via_lr)
{
	// `entry &= -4`: the PPU cannot fetch an unaligned word, so a far jump at an
	// odd address would never be reachable anyway. Aligning here rather than
	// rejecting keeps `ppu_form_branch_to_code`'s behaviour, which silently
	// aligns instead of failing.
	entry &= ~std::uint32_t{3};

	jumps_[entry] = FarJump{fnid, std::string(module_name), return_via_lr};
}

void FarJumpTable::remove(std::uint32_t entry, std::size_t size)
{
	// `ppu_remove_hle_instructions` erases the half-open range [start, end).
	// `size == 0` therefore removes nothing rather than everything; a caller
	// patching out an empty block should not silently unhook the whole table.
	// The end address is computed in 64 bits so a size that runs past the 32-bit
	// space cannot wrap back onto the start of the range.
	const std::uint64_t end = std::uint64_t{entry} + size;
	for (std::uint64_t addr = entry; addr < end; ++addr)
	{
		jumps_.erase(static_cast<std::uint32_t>(addr));
	}
}

const FarJump* FarJumpTable::find(std::uint32_t entry) const
{
	const auto it = jumps_.find(entry);
	return it == jumps_.end() ? nullptr : &it->second;
}

ExportCallResult FarJumpTable::call(PpuState& state, std::uint64_t now_ms) const
{
	return call_at(static_cast<std::uint32_t>(state.nia), state, now_ms);
}

ExportCallResult FarJumpTable::call_at(std::uint32_t entry, PpuState& state,
                                       std::uint64_t now_ms) const
{
	const FarJump* jump = find(entry);
	if (jump == nullptr)
	{
		return ExportCallResult::not_a_far_jump;
	}

	// A PSL1GHT import stub starts with `std r2, 0x28(r1)` before it loads the
	// target descriptor and branches to it. Callers rely on that side effect:
	// after the call they reload their TOC with `ld r2, 0x28(r1)`. Intercepting
	// at the stub means those instructions never execute, so reproduce the one
	// piece of stub state that outlives the call. Synthesized export stubs
	// (`return_via_lr == false`) have no such prologue and must not write.
	if (jump->return_via_lr)
	{
		device::guest_write_be64(state.mem, static_cast<std::uint32_t>(state.gpr[1] + 0x28),
		                         state.gpr[2]);
	}

	// r3..r10, all eight, unconditionally -- the reference copies the whole
	// window and does not trim it to the arity of the callee, so a handler must
	// not assume the registers above its own parameters are zero.
	device::CallArgs args;
	for (std::uint32_t i = 0; i < device::kMaxCallArgs; ++i)
	{
		args.set(i, state.gpr[3 + i]);
	}
	// f1..f13 are a separate argument sequence; the integer slots keep their
	// own numbering because a float parameter does not consume r3..r10.
	for (std::uint32_t i = 0; i < device::kMaxFloatArgs; ++i)
	{
		args.set_float(i, std::bit_cast<double>(state.fpr[1 + i]));
	}

	const device::CallContext context{&state.mem, now_ms, &state, state.kernel};

	std::uint64_t result = 0;
	if (!registry_.call(jump->module_name, jump->fnid, args, context, result))
	{
		// The stub stays in place but has no body, and leaving `nia` alone would
		// send the PPU on to execute the four bytes the stub occupies as
		// instructions. There is no "return an error to the caller" option -- the
		// guest called an address it was told was callable -- so this is reported
		// to the driver, which stops the thread.
		return ExportCallResult::unresolved_export;
	}

	state.gpr[3] = result;

	// Resume past the stub. The interpreter must not add its own fall-through
	// advance on top of this. A loaded image's import stub was entered by `bl`,
	// so LR is the continuation; a host-owned export stub is a four-byte
	// trampoline and resumes immediately after it.
	if (jump->return_via_lr)
	{
		state.nia = state.lr & ~std::uint64_t{3};
	}
	else
	{
		state.nia = static_cast<std::uint32_t>(entry + 4);
	}

	return state.blocked ? ExportCallResult::blocked : ExportCallResult::dispatched;
}

} // namespace cellforge::ppu
