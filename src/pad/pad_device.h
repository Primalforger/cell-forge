#pragma once

#include "device_registry.h"
#include "pad.h"

namespace cellforge::pad {

// Registers `cellPad` and every export the input model implements, resolving
// guest pointers through the registry's `MemorySpace`. The guest-visible
// `sys_io` library carries the pad exports plus the keyboard and mouse entry
// points, matching the console's export layout.
//
// The 19 exports registered here are the subset of RPCS3's 21 `cellPad*`
// entry points that the model actually answers. `cellPadPeriphGetInfo`,
// `cellPadPeriphGetData` and `cellPadFilterIIRInit` are deliberately absent
// rather than stubbed: an export that resolves but misbehaves is worse for a
// title than one that does not resolve.
void register_pad_exports(device::DeviceRegistry& registry, PadSystem& pad);

} // namespace cellforge::pad