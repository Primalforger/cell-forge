#include "devices.h"

#include "../kernel/imports.h"
#include "../ppu/state.h"
#include "pad_device.h"

namespace cellforge {

// Member order in the header is the initialisation order: the table binds to
// `registry_`, so `registry_` must already be alive.
EmulatedDevices::EmulatedDevices() : far_jumps_(registry_)
{
	pad::register_pad_exports(registry_, pad_);
	// The kernel-backed sysPrxForUser exports are stateless: they reach the
	// live PpuKernel through CallContext, so they can be registered here
	// before any kernel exists and remain valid across boots.
	kernel::register_sysprxforuser_exports(registry_);
	kernel::register_sys_fs_exports(registry_);
	kernel::register_cell_gcm_sys_exports(registry_);
	kernel::register_cell_sysutil_exports(registry_);
}

void EmulatedDevices::attach_to(ppu::PpuState& state)
{
	state.far_jumps = &far_jumps_;
}

} // namespace cellforge
