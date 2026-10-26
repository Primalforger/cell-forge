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

} // namespace cellforge::kernel
