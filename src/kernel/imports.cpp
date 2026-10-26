#include "imports.h"

#include "../device/device_registry.h"
#include "../device/guest_memory.h"
#include "../ppu/state.h"
#include "kernel.h"

#include <memory>

namespace cellforge::kernel {
namespace {

using device::CallArgs;
using device::CallContext;

u32 write_thread_id(const CallContext& ctx, const CallArgs& args)
{
	if (ctx.memory == nullptr || ctx.kernel == nullptr)
	{
		return device::kCellEfault;
	}
	if (!device::guest_write_be64(*ctx.memory, args.u32_at(0),
	                              static_cast<u64>(ctx.kernel->current_thread_id())))
	{
		return device::kCellEfault;
	}
	return device::kCellOk;
}

} // namespace

void register_sysprxforuser_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("sysPrxForUser");
	device::Module& mod = *module;

	// sys_initialize_tls(main_thread_id, tls_seg_addr, tls_seg_size,
	// tls_mem_size): the loader's TLS bootstrap. The reference signature also
	// carries a host-only ppu_thread& first argument, so these four are r3..r6.
	mod.add("sys_initialize_tls", [](const CallContext& ctx, const CallArgs& a) {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->initialize_process_tls(*ctx.cpu, a.u32_at(1), a.u32_at(2),
		                                          a.u32_at(3));
	});

	// sys_time_get_system_time(): full-width microseconds, unlike the Cell
	// error ABI most module calls use.
	mod.add("sys_time_get_system_time", [](const CallContext& ctx, const CallArgs&) -> u64 {
		return ctx.kernel != nullptr ? ctx.kernel->system_time_us() : 0;
	});

	// sys_ppu_thread_get_id(u64* thread_id): writes the executing virtual
	// thread id. The reference's u64 out-pointer is the first guest argument.
	mod.add("sys_ppu_thread_get_id", write_thread_id);

	registry.register_module(std::move(module));
}

} // namespace cellforge::kernel
