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

// Registers the `cellSpurs` attribute bootstrap. Only the attribute
// initializer is implemented; SPURS workloads/tasksets follow later.
void register_cell_spurs_exports(device::DeviceRegistry& registry);

// Registers the `sys_fs` module's cellFs* PRX wrappers. The guest-visible module
// name is `sys_fs` even though every export is named cellFs* (RPCS3 declares
// ppu_module_manager::cellFs as "sys_fs").
void register_sys_fs_exports(device::DeviceRegistry& registry);

// Registers the `cellGcmSys` module's GCM context/configuration surface. Flips
// complete synchronously and then run the guest flip handler.
void register_cell_gcm_sys_exports(device::DeviceRegistry& registry);

// Registers `cellSysmodule`'s load/unload/query surface. CellForge tracks
// reference counts only; the real PRX images are not loaded.
void register_cell_sysmodule_exports(device::DeviceRegistry& registry);

// Registers the `cellSysutil` module's video-output, system-parameter, and
// callback surface. The cellVideoOut* and callback-driven cellSaveData* exports
// live under cellSysutil in RPCS3 as well.
void register_cell_sysutil_exports(device::DeviceRegistry& registry);

// Registers the callback-free `cellGame` configuration surface (boot check,
// integer/string parameters, and content-permit paths).
void register_cell_game_exports(device::DeviceRegistry& registry);

// Registers `cellSaveData`'s non-callback list-item queries plus not-supported
// stubs for the import/export/list-delete callback family.
void register_cell_save_data_exports(device::DeviceRegistry& registry);

// Registers the `sceNp` surface as offline no-op stubs. JoJo imports the whole
// NP client at load time but only needs calls to resolve to keep booting.
void register_sce_np_exports(device::DeviceRegistry& registry);

void register_startup_compatibility_exports(device::DeviceRegistry& registry);

} // namespace cellforge::kernel
