#pragma once

#include "device_registry.h"
#include "far_jump.h"
#include "pad.h"

#include <cstddef>

namespace cellforge {

// The devices one emulated machine exposes to its guest, the module registry
// that fronts them, and the far-jump table that connects guest addresses to
// registry entries.
//
// This is the layer `boot_elf` previously lacked: there was nowhere to hang a
// device, so a guest `cellPad*` call had no path to the pad model no matter how
// complete that model was. Registering `cellPad` here means the export lookup
// and the pad behaviour are connected, and a guest call needs only an address
// and a module name to resolve.
//
// How a guest actually reaches an export: not by calling a C++ function, but by
// branching to an address that stands for one. On hardware the loader emits a
// stub per export and the ERMOD trampoline (`_sceErmodStart`) catches the call;
// the stubs reach the PPU as *far jumps*, which RPCS3 implements in
// `ppu_far_jumps_t` (`Emu/Cell/PPUThread.cpp:879`) by resolving
// `(module, fnid)` through the module manager. That mechanism, not the ERMOD
// argument-marshalling wrapper, is the part a guest module call actually runs
// through -- and it is the part that is now wired.
//
// `_sceErmodStart` itself is still not implemented: its marshalling lives in
// RPCS3's `Emu/FS/sys_ermod.h` and `Emu/Cell/Module.cpp`, neither of which is
// present in the reference checkout, so that wrapper is left unwritten rather
// than guessed. `FarJumpTable::call` takes the already-decoded r3-r10 window,
// which is exactly the seam such a wrapper feeds.
class EmulatedDevices
{
public:
    EmulatedDevices();

    // The table owns a reference to `registry_`, and a move would leave that
    // pointing at the old object. Copying it would duplicate a set of modules
    // behind `unique_ptr`s for no benefit. A machine's devices are built once and
    // then borrowed, so neither operation is needed.
    EmulatedDevices(const EmulatedDevices&) = delete;
    EmulatedDevices& operator=(const EmulatedDevices&) = delete;
    EmulatedDevices(EmulatedDevices&&) = delete;
    EmulatedDevices& operator=(EmulatedDevices&&) = delete;

    device::DeviceRegistry& registry() { return registry_; }
    const device::DeviceRegistry& registry() const { return registry_; }

    // Guest addresses that stand for a module export.
    ppu::FarJumpTable& far_jumps() { return far_jumps_; }
    const ppu::FarJumpTable& far_jumps() const { return far_jumps_; }

    // The pad model `cellPad` is registered against. A host input source drives
    // this directly (see src/input), which is the other half of the chain.
    pad::PadSystem& pad() { return pad_; }
    const pad::PadSystem& pad() const { return pad_; }

    std::size_t module_count() const { return registry_.module_count(); }

    // Points a PPU thread at this machine's devices, so `ppu_step` intercepts
    // branches into export stubs.
    //
    // Separate from construction because a thread outlives any one set of
    // devices only by accident: the alternative, handing out a `PpuState` from
    // here, would tie the interpreter's state to the device layer.
    //
    // Not `const`: the thread gets a mutable pointer to the table and can
    // therefore add or remove stubs, which a `const` method must not enable.
    void attach_to(ppu::PpuState& state);

private:
    device::DeviceRegistry registry_;
    pad::PadSystem pad_;
    ppu::FarJumpTable far_jumps_;
};

} // namespace cellforge
