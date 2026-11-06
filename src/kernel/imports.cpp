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

	// sys_lwmutex_create(lwmutex, attr): PRX wrapper around _sys_lwmutex_create.
	// Reference: Emu/Cell/Modules/sys_lwmutex_.cpp. The host builds the LV2
	// lwmutex from the attribute block and fills the guest control block.
	mod.add("sys_lwmutex_create", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_create_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("sys_lwmutex_lock", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_lock_prx(*ctx.cpu, a.u32_at(0), a.address_at(1));
	});

	mod.add("sys_lwmutex_unlock", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_unlock_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("sys_lwmutex_destroy", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->sys_lwmutex_destroy_prx(*ctx.cpu, a.u32_at(0));
	});

	// sys_process_exit(status): the reference's PRX wrapper locks the atexit
	// mutex and then calls `_sys_process_exit(ppu, status, 0, 0)`
	// (Emu/Cell/Modules/sysPrxForUser.cpp). There is no atexit hook here, so the
	// observable contract is the syscall: stage it on the thread and let the
	// scheduler service it after the far jump, exactly as a guest `sc` would.
	mod.add("sys_process_exit", [](const CallContext& ctx, const CallArgs& a) -> u64 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		const s32 status = a.s32_at(0);
		ctx.cpu->syscall = kSysProcessExit;
		ctx.cpu->halted = true;
		return static_cast<u64>(static_cast<s64>(status));
	});

	// _sys_process_atexitspawn(func) / _sys_process_at_Exitspawn(func): store
	// the first guest hook in the matching one-shot global.
	mod.add("_sys_process_atexitspawn", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->process_atexitspawn_prx(a.address_at(0));
	});

	mod.add("_sys_process_at_Exitspawn", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->process_at_exitspawn_prx(a.address_at(0));
	});

	registry.register_module(std::move(module));
}

void register_sys_fs_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("sys_fs");
	device::Module& mod = *module;

	// cellFsOpen(path, flags, fd*, arg, size) forwards to sys_fs_open with a
	// mode derived from O_CREAT. The reference validates fd before the syscall.
	mod.add("cellFsOpen", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_open_prx(*ctx.cpu, a.u32_at(0), a.s32_at(1),
		                                    a.u32_at(2), a.u32_at(3),
		                                    a.address_at(4));
	});

	mod.add("cellFsRead", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_read_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                    a.address_at(2), a.u32_at(3));
	});

	mod.add("cellFsWrite", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_write_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                     a.address_at(2), a.u32_at(3));
	});

	mod.add("cellFsClose", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_close_prx(*ctx.cpu, a.u32_at(0));
	});

	mod.add("cellFsLseek", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_lseek_prx(*ctx.cpu, a.u32_at(0),
		                                     static_cast<s64>(a.raw(1)),
		                                     a.u32_at(2), a.u32_at(3));
	});

	mod.add("cellFsFstat", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_fs_fstat_prx(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	registry.register_module(std::move(module));
}

void register_cell_gcm_sys_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellGcmSys");
	device::Module& mod = *module;

	// _cellGcmInitBody(context**, cmdSize, ioSize, ioAddress): allocates the
	// guest context/control blocks and publishes the context address.
	mod.add("_cellGcmInitBody", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_init_body(*ctx.cpu, a.u32_at(0), a.u32_at(1),
		                                      a.u32_at(2), a.u32_at(3));
	});

	// cellGcmCallback(context, count): hidden function descriptor installed in
	// CellGcmContextData.callback by _cellGcmInitBody. The guest invokes it
	// through an indirect function-descriptor call when the FIFO fills.
	mod.add("cellGcmCallback",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_callback(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	},
	        device::ExportFlags::hidden);

	// cellGcmAddressToOffset(address, offset*): local memory maps from
	// 0xC0000000, IO memory from the address passed to _cellGcmInitBody.
	mod.add("cellGcmAddressToOffset", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_address_to_offset(*ctx.cpu, a.u32_at(0),
		                                              a.u32_at(1));
	});

	mod.add("cellGcmGetConfiguration", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_get_configuration(*ctx.cpu, a.u32_at(0));
	});

	mod.add("cellGcmGetControlRegister", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_control_register()
		                             : 0;
	});

	mod.add("cellGcmGetDefaultCommandWordSize",
	        [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr
		           ? ctx.kernel->cell_gcm_get_default_command_word_size()
		           : 0;
	});

	mod.add("cellGcmGetDefaultSegmentWordSize",
	        [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr
		           ? ctx.kernel->cell_gcm_get_default_segment_word_size()
		           : 0;
	});

	mod.add("cellGcmSetDefaultFifoSize", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_default_fifo_size(a.u32_at(0),
		                                                  a.u32_at(1));
	});

	mod.add("cellGcmSetDisplayBuffer", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_display_buffer(
		    a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3), a.u32_at(4));
	});

	mod.add("cellGcmGetFlipStatus", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_get_flip_status() : 0;
	});

	mod.add("cellGcmResetFlipStatus", [](const CallContext& ctx, const CallArgs&) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_reset_flip_status()
		                             : device::kCellEfault;
	});

	mod.add("cellGcmSetFlipMode", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_set_flip_mode(a.u32_at(0))
		                             : device::kCellEfault;
	});

	mod.add("_cellGcmSetFlipCommand", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_flip_command(*ctx.cpu, a.u32_at(0), a.u32_at(1));
	});

	mod.add("_cellGcmSetFlipCommandWithWaitLabel",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_gcm_set_flip_command_with_wait_label(
		    *ctx.cpu, a.u32_at(0), a.u32_at(1), a.u32_at(2), a.u32_at(3));
	});

	mod.add("_cellGcmFunc15", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		return ctx.kernel != nullptr ? ctx.kernel->cell_gcm_func15(a.u32_at(0))
		                             : device::kCellEfault;
	});

	registry.register_module(std::move(module));
}

void register_cell_sysutil_exports(device::DeviceRegistry& registry)
{
	auto module = std::make_unique<device::Module>("cellSysutil");
	device::Module& mod = *module;

	// cellVideoOutGetState(videoOut, deviceIndex, state*): report the primary
	// output as an enabled 720p/16:9 RGB display.
	mod.add("cellVideoOutGetState", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_video_out_get_state(*ctx.cpu, a.u32_at(0),
		                                            a.u32_at(1), a.u32_at(2));
	});

	// cellVideoOutGetResolution(resolutionId, resolution*): fill the 16-bit
	// width/height pair the sample uses for its display buffers.
	mod.add("cellVideoOutGetResolution",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_video_out_get_resolution(*ctx.cpu, a.u32_at(0),
		                                                 a.u32_at(1));
	});

	// cellVideoOutConfigure(videoOut, config*, option*, waitForEvent).
	mod.add("cellVideoOutConfigure", [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.cpu == nullptr || ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_video_out_configure(*ctx.cpu, a.u32_at(0),
		                                            a.u32_at(1), a.u32_at(2),
		                                            a.u32_at(3));
	});

	// cellSysutilRegisterCallback(slot, func, userdata): four callback slots,
	// matching RPCS3's cellSysutil callback table.
	mod.add("cellSysutilRegisterCallback",
	        [](const CallContext& ctx, const CallArgs& a) -> u32 {
		if (ctx.kernel == nullptr)
		{
			return device::kCellEfault;
		}
		return ctx.kernel->cell_sysutil_register_callback(a.u32_at(0),
		                                                  a.u32_at(1),
		                                                  a.u32_at(2));
	});

	registry.register_module(std::move(module));
}

} // namespace cellforge::kernel
