#pragma once

namespace cellforge::device {
class DeviceRegistry;
}

namespace cellforge::kernel {

// Registers the part of sysPrxForUser that CellForge implements natively:
// the process TLS bootstrap, the guest system clock, and the thread-id query.
// Handlers are stateless; they reach the running kernel through
// device::CallContext::kernel, so a registry can outlive any one boot.
void register_sysprxforuser_exports(device::DeviceRegistry& registry);

// Registers the `sys_fs` module's cellFs* PRX wrappers. The guest-visible module
// name is `sys_fs` even though every export is named cellFs* (RPCS3 declares
// ppu_module_manager::cellFs as "sys_fs").
void register_sys_fs_exports(device::DeviceRegistry& registry);

// Registers the `cellGcmSys` module's GCM context/configuration surface. The
// RSX command stream is not consumed yet; flips complete immediately.
void register_cell_gcm_sys_exports(device::DeviceRegistry& registry);

// Registers the `cellSysutil` module's video-output and callback surface. The
// cellVideoOut* exports live under cellSysutil in RPCS3 as well.
void register_cell_sysutil_exports(device::DeviceRegistry& registry);

} // namespace cellforge::kernel
