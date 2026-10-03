#include "devices.h"

#include "../ppu/state.h"
#include "pad_device.h"

namespace cellforge {

// Member order in the header is the initialisation order: the table binds to
// `registry_`, so `registry_` must already be alive.
EmulatedDevices::EmulatedDevices() : far_jumps_(registry_)
{
	pad::register_pad_exports(registry_, pad_);
}

void EmulatedDevices::attach_to(ppu::PpuState& state)
{
	state.far_jumps = &far_jumps_;
}

} // namespace cellforge
