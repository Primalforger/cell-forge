#include "pad_device.h"

#include "fnid.h"
#include "guest_memory.h"

#include <array>
#include <memory>

namespace cellforge::pad {
namespace {

using device::CallArgs;
using device::CallContext;
using device::kCellEfault;
using device::kCellOk;

// `PadSystem` entry points that are also reads return either a pad error or a
// length code from the same `u32`, which is how the model was written to mirror
// the reference's fused signatures. Every pad error is at or above
// `kErrorBase`, and no length code is (the largest is `kLenChangeSensorOn`,
// 24), so the ranges separate cleanly.
inline bool is_pad_error(std::uint32_t value)
{
	return value >= kErrorBase;
}

// Every pointer-taking entry point in the reference answers INVALID_PARAMETER
// for a null out-pointer rather than faulting (cellPad.cpp:706, 740, 792, 824,
// 878, 922, 967, 1016 and 1230).
inline bool is_null_pointer(std::uint64_t ea)
{
	return ea == 0;
}

// Guest struct offsets in bytes, from RPCS3 `Emu/Cell/Modules/cellPad.h` and
// `Emu/Io/pad_types.h`. The fields are XDR (big-endian) and the structs carry no
// padding, so each offset is a plain sum of field widths.
//
//   CellPadData     { be_t<s32> len; be_t<u16> button[64]; }
//   CellPadInfo     { be_t<u32> max_connect, now_connect, system_info;
//                     be_t<u16> vendor_id[127], product_id[127]; u8 status[127]; }
//   CellPadInfo2    { be_t<u32> max_connect, now_connect, system_info;
//                     be_t<u32> port_status[7], port_setting[7],
//                              device_capability[7], device_type[7]; }
//   CellPadCapabilityInfo { be_t<u32> info[32]; }
//   CellPadActParam { u8 motor[2]; u8 reserved[6]; }
constexpr std::uint32_t kOffCellPadDataLen = 0;
constexpr std::uint32_t kOffCellPadDataButton = 4;
constexpr std::uint32_t kOffCellPadInfoMaxConnect = 0;
constexpr std::uint32_t kOffCellPadInfoNowConnect = 4;
constexpr std::uint32_t kOffCellPadInfoSystemInfo = 8;
constexpr std::uint32_t kOffCellPadInfoVendorId = 12;
constexpr std::uint32_t kOffCellPadInfoProductId = 12 + 2 * kCellMaxPads;
constexpr std::uint32_t kOffCellPadInfoStatus = 12 + 4 * kCellMaxPads;
constexpr std::uint32_t kOffCellPadInfo2PortStatus = 12;
constexpr std::uint32_t kOffCellPadInfo2PortSetting = 12 + 4 * kPadMaxPortNum;
constexpr std::uint32_t kOffCellPadInfo2DeviceCapability = 12 + 8 * kPadMaxPortNum;
constexpr std::uint32_t kOffCellPadInfo2DeviceType = 12 + 12 * kPadMaxPortNum;
constexpr std::uint32_t kOffCellPadCapabilityInfo = 0;
constexpr std::uint32_t kOffCellPadActParamMotor = 0;

// Writes the `CellPadData` a read produced.
//
// The length field is written unconditionally -- the reference assigns
// `data->len` on every path, including the no-change path (cellPad.cpp:364).
// The button slots are only written when the length is non-zero, because the
// reference guards its slot writes behind `if (data->len >
// CELL_PAD_LEN_NO_CHANGE)` (cellPad.cpp:570) and leaves the guest's own memory
// alone otherwise.
bool write_cell_pad_data(memory::MemorySpace& mem, std::uint32_t ea, std::uint32_t len,
                         const std::array<u16, kPadMaxCodes>& button)
{
	if (len > kPadMaxCodes)
	{
		return false;
	}
	if (!device::guest_write_be32(mem, ea + kOffCellPadDataLen, len))
	{
		return false;
	}
	if (len == kLenNoChange)
	{
		return true;
	}
	for (std::uint32_t i = 0; i < len; ++i)
	{
		if (!device::guest_write_be16(mem, ea + kOffCellPadDataButton + 2 * i, button[i]))
		{
			return false;
		}
	}
	return true;
}

// Reads every slot of a guest `CellPadData`.
//
// All 64 slots, not just the ones the current port setting would report: the
// LDD path stores the whole buffer and `cellPadGetData` copies out of it
// verbatim, so reading only the reported prefix would truncate what the guest
// inserted.
bool read_cell_pad_data(const memory::MemorySpace& mem, std::uint32_t ea,
                        std::array<u16, kPadMaxCodes>& button)
{
	for (std::uint32_t i = 0; i < kPadMaxCodes; ++i)
	{
		if (!device::guest_read_be16(mem, ea + kOffCellPadDataButton + 2 * i, button[i]))
		{
			return false;
		}
	}
	return true;
}

// Fails the call as a Cell fault rather than dereferencing a missing
// MemorySpace. Handlers that only return scalars never reach this.
template <typename Body>
std::uint32_t with_memory(const CallContext& ctx, Body body)
{
	if (ctx.memory == nullptr)
	{
		return kCellEfault;
	}
	return body(*ctx.memory);
}

} // namespace

void register_pad_exports(device::DeviceRegistry& registry, PadSystem& pad)
{
	// Handed to the registry, which owns it: a `Module` that outlived this
	// function as a local would leave the registry holding a dead pointer.
	auto module = std::make_unique<device::Module>("cellPad");
	device::Module& mod = *module;

	// The reference signatures carry an RPCS3-internal `ppu_thread&` first
	// parameter on the two lifecycle calls (`cellPadInit` and `cellPadEnd`).
	// That is not part of the guest ABI, so it is not counted as a call
	// argument: the guest still passes only `max_connect`, in r3.

	// cellPadInit(max_connect)
	mod.add("cellPadInit",
	           [&pad](const CallContext&, const CallArgs& a) { return pad.init(a.u32_at(0)); });

	// cellPadEnd()
	mod.add("cellPadEnd", [&pad](const CallContext&, const CallArgs&) { return pad.end(); });

	// cellPadClearBuf(port_no)
	mod.add("cellPadClearBuf", [&pad](const CallContext&, const CallArgs& a) {
		return pad.clear_buf(a.u32_at(0));
	});

	// cellPadGetData(port_no, data)
	mod.add("cellPadGetData", [&pad](const CallContext& ctx, const CallArgs& a) {
		const u32 port = a.u32_at(0);
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(1));
		if (is_null_pointer(ea))
		{
			return kErrorInvalidParameter;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) {
			const u32 result = pad.read_data(port, ctx.now_ms);
			if (is_pad_error(result))
			{
				return result;
			}
			if (!write_cell_pad_data(mem, ea, result, pad.out_data(port)))
			{
				return kCellEfault;
			}
			return kCellOk;
		});
	});

	// cellPadGetRawData(port_no, data)
	//
	// Validated but writes nothing: the reference's memcpy is commented out at
	// cellPad.cpp:838, so the guest's buffer comes back untouched.
	mod.add("cellPadGetRawData", [&pad](const CallContext&, const CallArgs& a) {
		if (is_null_pointer(a.address_at(1)))
		{
			return kErrorInvalidParameter;
		}
		return pad.get_raw_data(a.u32_at(0));
	});

	// cellPadGetDataExtra(port_no, device_type, data)
	//
	// One read, not two: `get_data_extra` performs the read itself and clears
	// the two trailing slots, so reading first would consume the change and
	// leave the extra read reporting no change.
	mod.add("cellPadGetDataExtra", [&pad](const CallContext& ctx, const CallArgs& a) {
		const u32 port = a.u32_at(0);
		const std::uint32_t type_ea = static_cast<std::uint32_t>(a.address_at(1));
		const std::uint32_t data_ea = static_cast<std::uint32_t>(a.address_at(2));
		if (is_null_pointer(data_ea))
		{
			return kErrorInvalidParameter;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) {
			if (const u32 err = pad.get_data_extra(port, ctx.now_ms); err != kErrorNone)
			{
				return err;
			}
			// A null device_type is explicitly not an error (cellPad.cpp:718).
			if (type_ea != 0 && !device::guest_write_be32(mem, type_ea, kDevTypeStandard))
			{
				return kCellEfault;
			}
			if (!write_cell_pad_data(mem, data_ea, pad.data_len(port), pad.out_data(port)))
			{
				return kCellEfault;
			}
			// These two are cleared *outside* the `len > NO_CHANGE` guard that
			// covers the rest of the buffer (cellPad.cpp:722-723). A BD remote has
			// no sensor slots, so the reference writes them even when the read
			// reported no change and `write_cell_pad_data` wrote nothing at all.
			// The model already zeroes them in its own buffer; they still have to
			// reach the guest's.
			if (!device::guest_write_be16(mem, data_ea + kOffCellPadDataButton + 2 * 24, 0) ||
			    !device::guest_write_be16(mem, data_ea + kOffCellPadDataButton + 2 * 25, 0))
			{
				return kCellEfault;
			}
			return kCellOk;
		});
	});

	// cellPadSetActDirect(port_no, param)
	mod.add("cellPadSetActDirect", [&pad](const CallContext& ctx, const CallArgs& a) {
		const u32 port = a.u32_at(0);
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(1));
		if (is_null_pointer(ea))
		{
			return kErrorInvalidParameter;
		}
		std::array<u8, kPadActuatorMax> motors{};
		const u32 err = with_memory(ctx, [&](memory::MemorySpace& mem) {
			for (u32 i = 0; i < kPadActuatorMax; ++i)
			{
				if (!device::guest_read_u8(mem, ea + kOffCellPadActParamMotor + i, motors[i]))
				{
					return kCellEfault;
				}
			}
			return kCellOk;
		});
		return err != kCellOk ? err : pad.set_act_direct(port, motors);
	});

	// cellPadGetInfo(info)
	mod.add("cellPadGetInfo", [&pad](const CallContext& ctx, const CallArgs& a) {
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(0));
		if (is_null_pointer(ea))
		{
			return kErrorInvalidParameter;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) {
			u32 max_connect = 0;
			u32 now_connect = 0;
			u32 system_info = 0;
			std::array<u16, kCellMaxPads> vendor{};
			std::array<u16, kCellMaxPads> product{};
			std::array<u8, kCellMaxPads> status{};
			const u32 err = pad.get_info(max_connect, now_connect, system_info, vendor, product,
			                             status);
			if (err != kErrorNone)
			{
				return err;
			}
			if (!device::guest_write_be32(mem, ea + kOffCellPadInfoMaxConnect, max_connect) ||
			    !device::guest_write_be32(mem, ea + kOffCellPadInfoNowConnect, now_connect) ||
			    !device::guest_write_be32(mem, ea + kOffCellPadInfoSystemInfo, system_info))
			{
				return kCellEfault;
			}
			for (u32 i = 0; i < kCellMaxPads; ++i)
			{
				if (!device::guest_write_be16(mem, ea + kOffCellPadInfoVendorId + 2 * i,
				                              vendor[i]) ||
				    !device::guest_write_be16(mem, ea + kOffCellPadInfoProductId + 2 * i,
				                              product[i]) ||
				    !device::guest_write_u8(mem, ea + kOffCellPadInfoStatus + i, status[i]))
				{
					return kCellEfault;
				}
			}
			return kCellOk;
		});
	});

	// cellPadGetInfo2(info)
	mod.add("cellPadGetInfo2", [&pad](const CallContext& ctx, const CallArgs& a) {
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(0));
		if (is_null_pointer(ea))
		{
			return kErrorInvalidParameter;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) {
			u32 max_connect = 0;
			u32 now_connect = 0;
			u32 system_info = 0;
			std::array<u32, kPadMaxPortNum> port_status{};
			std::array<u32, kPadMaxPortNum> port_setting{};
			std::array<u32, kPadMaxPortNum> capability{};
			std::array<u32, kPadMaxPortNum> device_type{};
			const u32 err = pad.get_info2(max_connect, now_connect, system_info, port_status,
			                              port_setting, capability, device_type);
			if (err != kErrorNone)
			{
				return err;
			}
			if (!device::guest_write_be32(mem, ea + kOffCellPadInfoMaxConnect, max_connect) ||
			    !device::guest_write_be32(mem, ea + kOffCellPadInfoNowConnect, now_connect) ||
			    !device::guest_write_be32(mem, ea + kOffCellPadInfoSystemInfo, system_info))
			{
				return kCellEfault;
			}
			for (u32 i = 0; i < kPadMaxPortNum; ++i)
			{
				if (!device::guest_write_be32(mem, ea + kOffCellPadInfo2PortStatus + 4 * i,
				                              port_status[i]) ||
				    !device::guest_write_be32(mem, ea + kOffCellPadInfo2PortSetting + 4 * i,
				                              port_setting[i]) ||
				    !device::guest_write_be32(mem, ea + kOffCellPadInfo2DeviceCapability + 4 * i,
				                              capability[i]) ||
				    !device::guest_write_be32(mem, ea + kOffCellPadInfo2DeviceType + 4 * i,
				                              device_type[i]))
				{
					return kCellEfault;
				}
			}
			return kCellOk;
		});
	});

	// cellPadGetCapabilityInfo(port_no, info)
	mod.add("cellPadGetCapabilityInfo", [&pad](const CallContext& ctx, const CallArgs& a) {
		const u32 port = a.u32_at(0);
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(1));
		if (is_null_pointer(ea))
		{
			return kErrorInvalidParameter;
		}
		std::array<u32, kPadMaxCapabilityInfo> info{};
		const u32 err = pad.get_capability_info(port, info);
		if (err != kErrorNone)
		{
			return err;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) {
			for (u32 i = 0; i < kPadMaxCapabilityInfo; ++i)
			{
				if (!device::guest_write_be32(mem, ea + kOffCellPadCapabilityInfo + 4 * i,
				                              info[i]))
				{
					return kCellEfault;
				}
			}
			return kCellOk;
		});
	});

	// cellPadSetPortSetting(port_no, port_setting)
	mod.add("cellPadSetPortSetting", [&pad](const CallContext&, const CallArgs& a) {
		return pad.set_port_setting(a.u32_at(0), a.u32_at(1));
	});

	// cellPadInfoPressMode(port_no)
	mod.add("cellPadInfoPressMode", [&pad](const CallContext&, const CallArgs& a) {
		return pad.info_press_mode(a.u32_at(0));
	});

	// cellPadInfoSensorMode(port_no)
	mod.add("cellPadInfoSensorMode", [&pad](const CallContext&, const CallArgs& a) {
		return pad.info_sensor_mode(a.u32_at(0));
	});

	// cellPadSetPressMode(port_no, mode)
	mod.add("cellPadSetPressMode", [&pad](const CallContext&, const CallArgs& a) {
		return pad.set_press_mode(a.u32_at(0), a.u32_at(1));
	});

	// cellPadSetSensorMode(port_no, mode)
	mod.add("cellPadSetSensorMode", [&pad](const CallContext&, const CallArgs& a) {
		return pad.set_sensor_mode(a.u32_at(0), a.u32_at(1));
	});

	// cellPadLddRegisterController()
	mod.add("cellPadLddRegisterController", [&pad](const CallContext&, const CallArgs&) {
		return pad.ldd_register_controller();
	});

	// cellPadLddDataInsert(handle, data)
	mod.add("cellPadLddDataInsert", [&pad](const CallContext& ctx, const CallArgs& a) {
		const s32 handle = a.s32_at(0);
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(1));
		// The reference checks the handle range and the null pointer together,
		// before dereferencing anything (cellPad.cpp:1230). Reproducing the
		// range check here keeps a bad handle reporting INVALID_PARAMETER rather
		// than faulting on a pointer the reference would never have read. The
		// LDD check itself stays inside the model, which owns that state.
		if (handle < 0 || static_cast<u32>(handle) >= kCellMaxPads || is_null_pointer(ea))
		{
			return kErrorInvalidParameter;
		}
		std::array<u16, kPadMaxCodes> data{};
		const u32 err = with_memory(ctx, [&](memory::MemorySpace& mem) {
			return read_cell_pad_data(mem, ea, data) ? kCellOk : kCellEfault;
		});
		return err != kCellOk ? err : pad.ldd_data_insert(handle, data);
	});

	// cellPadLddGetPortNo(handle)
	mod.add("cellPadLddGetPortNo", [&pad](const CallContext&, const CallArgs& a) {
		return pad.ldd_get_port_no(a.s32_at(0));
	});

	// cellPadLddUnregisterController(handle)
	mod.add("cellPadLddUnregisterController", [&pad](const CallContext&, const CallArgs& a) {
		return pad.ldd_unregister_controller(a.s32_at(0));
	});

	registry.register_module(std::move(module));
}

} // namespace cellforge::pad