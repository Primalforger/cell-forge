#pragma once

#include "device_registry.h"
#include "pad.h"

#include <cstddef>

namespace cellforge {

// The devices one emulated machine exposes to its guest, and the module
// registry that fronts them.
//
// This is the layer `boot_elf` previously lacked: there was nowhere to hang a
// device, so a guest `cellPad*` call had no path to the pad model no matter how
// complete that model was. Registering `cellPad` here means the export lookup
// and the pad behaviour are finally connected, and a guest call needs only an
// address and a module name to resolve.
//
// What is *not* wired is the entry point. On hardware a guest reaches a module
// export through the ERMOD trampoline (`_sceErmodStart`), whose argument
// marshalling lives in RPCS3's `Emu/FS/sys_ermod.h` and `Emu/Cell/Module.cpp`.
// Neither file is present in the reference checkout this project derives from,
// so the marshalling is left unwritten rather than guessed. `DeviceRegistry::call`
// takes the already-decoded arguments, which is exactly the seam such an entry
// point would feed.
class EmulatedDevices
{
public:
	EmulatedDevices();

	device::DeviceRegistry& registry() { return registry_; }
	const device::DeviceRegistry& registry() const { return registry_; }

	// The pad model `cellPad` is registered against. A host input source drives
	// this directly (see src/input), which is the other half of the chain.
	pad::PadSystem& pad() { return pad_; }
	const pad::PadSystem& pad() const { return pad_; }

	std::size_t module_count() const { return registry_.module_count(); }

private:
	device::DeviceRegistry registry_;
	pad::PadSystem pad_;
};

} // namespace cellforge