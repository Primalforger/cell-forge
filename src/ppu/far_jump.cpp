#include "far_jump.h"

#include "../device/device_registry.h"
#include "state.h"

namespace cellforge::ppu {

void FarJumpTable::add_export(std::uint32_t entry, std::string_view module_name, std::uint32_t fnid)
{
	// `entry &= -4`: the PPU cannot fetch an unaligned word, so a far jump at an
	// odd address would never be reachable anyway. Aligning here rather than
	// rejecting keeps `ppu_form_branch_to_code`'s behaviour, which silently
	// aligns instead of failing.
	entry &= ~std::uint32_t{3};

	jumps_[entry] = FarJump{fnid, std::string(module_name)};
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

	// r3..r10, all eight, unconditionally -- the reference copies the whole
	// window and does not trim it to the arity of the callee, so a handler must
	// not assume the registers above its own parameters are zero.
	device::CallArgs args;
	for (std::uint32_t i = 0; i < device::kMaxCallArgs; ++i)
	{
		args.set(i, state.gpr[3 + i]);
	}

	const device::CallContext context{&state.mem, now_ms};

	std::uint32_t result = 0;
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
	// advance on top of this.
	state.nia = static_cast<std::uint32_t>(entry + 4);

	return ExportCallResult::dispatched;
}

} // namespace cellforge::ppu
