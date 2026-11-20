#include "pad_device.h"

#include "fnid.h"
#include "guest_memory.h"

#include <array>
#include <memory>
#include <string>
#include <utility>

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

namespace {

// The console registers the pad exports in the `sys_io` library (RPCS3's
// `REG_FUNC(sys_io, cellPad*)`), not in a library named `cellPad`. The helper
// takes the module so the same handlers can be registered under both names:
// `sys_io` is what guest ELFs import, and `cellPad` is what the existing
// internal callers and tests use.
void add_pad_exports(device::Module& mod, PadSystem& pad)
{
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
}

// The console also exports the keyboard and mouse entry points from `sys_io`
// (RPCS3 `REG_FUNC(sys_io, cellKb*)` / `cellMouse*`). A title imports the
// library, not the C++ source file, so registering only the pad names leaves
// `cellKbInit` and friends unresolved even though the pad model works.
//
// CellForge currently models no physical keyboard or mouse-> The state below is
// deliberately small: lifecycle calls and the information/configuration calls
// answer the way an initialized system with zero connected devices does. Reads
// and per-device configuration then report NO_DEVICE, which is also how the
// reference behaves before a device is attached.
constexpr std::uint32_t kCellKbErrorFatal = 0x80121001u;
constexpr std::uint32_t kCellKbErrorInvalidParameter = 0x80121002u;
constexpr std::uint32_t kCellKbErrorAlreadyInitialized = 0x80121003u;
constexpr std::uint32_t kCellKbErrorUninitialized = 0x80121004u;
constexpr std::uint32_t kCellKbErrorNoDevice = 0x80121007u;
constexpr std::uint32_t kCellKbErrorSysSettingFailed = 0x80121008u;

constexpr std::uint32_t kCellMouseErrorInvalidParameter = 0x80121202u;
constexpr std::uint32_t kCellMouseErrorAlreadyInitialized = 0x80121203u;
constexpr std::uint32_t kCellMouseErrorUninitialized = 0x80121204u;
constexpr std::uint32_t kCellMouseErrorNoDevice = 0x80121207u;

constexpr std::uint32_t kCellKbMaxKeyboards = 127;
constexpr std::uint32_t kCellKbMaxKeycodes = 62;
constexpr std::uint32_t kCellMaxMice = 127;

// Struct sizes and offsets from RPCS3 `Emu/Cell/Modules/cellKb.h` and
// `cellMouse.h`. All fields are XDR (big-endian) and the structures have no
// padding.
constexpr std::uint32_t kCellKbInfoSize = 12 + kCellKbMaxKeyboards;
constexpr std::uint32_t kCellKbInfoMaxConnect = 0;
constexpr std::uint32_t kCellKbInfoNowConnect = 4;
constexpr std::uint32_t kCellKbInfoFlags = 8;
constexpr std::uint32_t kCellKbInfoStatus = 12;

constexpr std::uint32_t kCellKbDataSize = 12 + 2 * kCellKbMaxKeycodes;
constexpr std::uint32_t kCellKbDataLed = 0;
constexpr std::uint32_t kCellKbDataMkey = 4;
constexpr std::uint32_t kCellKbDataLen = 8;

constexpr std::uint32_t kCellKbConfigSize = 12;
constexpr std::uint32_t kCellKbConfigArrange = 0;
constexpr std::uint32_t kCellKbConfigReadMode = 4;
constexpr std::uint32_t kCellKbConfigCodeType = 8;

constexpr std::uint32_t kCellMouseInfoSize = 12 + 2 * 2 * kCellMaxMice + kCellMaxMice;
constexpr std::uint32_t kCellMouseInfoMaxConnect = 0;
constexpr std::uint32_t kCellMouseInfoNowConnect = 4;
constexpr std::uint32_t kCellMouseInfoFlags = 8;

constexpr std::uint32_t kCellMouseDataSize = 6;

struct KeyboardState
{
	bool initialized = false;
	std::uint32_t max_connect = 0;
	std::uint32_t arrange = 0;
	std::uint32_t read_mode = 0;
	std::uint32_t code_type = 0;
};

struct MouseState
{
	bool initialized = false;
	std::uint32_t max_connect = 0;
};

bool write_zeroed(memory::MemorySpace& mem, std::uint32_t ea, std::uint32_t size)
{
	for (std::uint32_t i = 0; i < size; ++i)
	{
		if (!device::guest_write_u8(mem, ea + i, 0))
		{
			return false;
		}
	}
	return true;
}

void add_kb_exports(device::Module& mod, std::shared_ptr<KeyboardState> kb)
{
	// cellKbInit(max_connect)
	mod.add("cellKbInit", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (kb->initialized)
		{
			return kCellKbErrorAlreadyInitialized;
		}
		const std::uint32_t max_connect = a.u32_at(0);
		if (max_connect == 0 || max_connect > kCellKbMaxKeyboards)
		{
			return kCellKbErrorInvalidParameter;
		}
		kb->initialized = true;
		kb->max_connect = max_connect;
		return kCellOk;
	});

	// cellKbEnd()
	mod.add("cellKbEnd", [kb](const CallContext&, const CallArgs&) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		kb->initialized = false;
		kb->max_connect = 0;
		return kCellOk;
	});

	// cellKbClearBuf(port_no)
	mod.add("cellKbClearBuf", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellKbMaxKeyboards)
		{
			return kCellKbErrorInvalidParameter;
		}
		return kCellKbErrorNoDevice;
	});

	// cellKbCnvRawCode(arrange, mkey, led, rawcode)
	mod.add("cellKbCnvRawCode", [](const CallContext&, const CallArgs& a) -> std::uint64_t {
		const std::uint16_t rawcode = static_cast<std::uint16_t>(a.u32_at(3) & 0xffffu);
		// No layout conversion is needed while no keyboard can produce input.
		// Preserve the reference's convention that non-printable keys carry the
		// RAWDAT marker; printable codes pass through unchanged.
		if (rawcode < 0x20u || rawcode >= 0x80u)
		{
			return static_cast<std::uint64_t>(rawcode | 0x8000u);
		}
		return rawcode;
	});

	// cellKbGetInfo(info)
	mod.add("cellKbGetInfo", [kb](const CallContext& ctx, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(0));
		if (ea == 0)
		{
			return kCellKbErrorInvalidParameter;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) -> std::uint64_t {
			if (!write_zeroed(mem, ea, kCellKbInfoSize) ||
			    !device::guest_write_be32(mem, ea + kCellKbInfoMaxConnect, kb->max_connect) ||
			    !device::guest_write_be32(mem, ea + kCellKbInfoNowConnect, 0) ||
			    !device::guest_write_be32(mem, ea + kCellKbInfoFlags, 0))
			{
				return kCellEfault;
			}
			return kCellOk;
		});
	});

	// cellKbRead(port_no, data)
	mod.add("cellKbRead", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellKbMaxKeyboards || a.address_at(1) == 0)
		{
			return kCellKbErrorInvalidParameter;
		}
		return kCellKbErrorNoDevice;
	});

	// cellKbSetCodeType(port_no, type)
	mod.add("cellKbSetCodeType", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellKbMaxKeyboards || a.u32_at(1) > 1)
		{
			return kCellKbErrorInvalidParameter;
		}
		kb->code_type = a.u32_at(1);
		return kCellOk;
	});

	// cellKbSetLEDStatus(port_no, led)
	mod.add("cellKbSetLEDStatus", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellKbMaxKeyboards)
		{
			return kCellKbErrorInvalidParameter;
		}
		if (a.u32_at(1) > 7)
		{
			return kCellKbErrorSysSettingFailed;
		}
		return kCellKbErrorFatal;
	});

	// cellKbSetReadMode(port_no, read_mode)
	mod.add("cellKbSetReadMode", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellKbMaxKeyboards || a.u32_at(1) > 1)
		{
			return kCellKbErrorInvalidParameter;
		}
		kb->read_mode = a.u32_at(1);
		return kCellOk;
	});

	// cellKbGetConfiguration(port_no, config)
	mod.add("cellKbGetConfiguration", [kb](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!kb->initialized)
		{
			return kCellKbErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellKbMaxKeyboards)
		{
			return kCellKbErrorInvalidParameter;
		}
		if (a.address_at(1) == 0)
		{
			return kCellKbErrorInvalidParameter;
		}
		return kCellKbErrorNoDevice;
	});
}

void add_mouse_exports(device::Module& mod, std::shared_ptr<MouseState> mouse)
{
	// cellMouseInit(max_connect)
	mod.add("cellMouseInit", [mouse](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (mouse->initialized)
		{
			return kCellMouseErrorAlreadyInitialized;
		}
		const std::uint32_t max_connect = a.u32_at(0);
		if (max_connect == 0 || max_connect > kCellMaxMice)
		{
			return kCellMouseErrorInvalidParameter;
		}
		mouse->initialized = true;
		mouse->max_connect = max_connect;
		return kCellOk;
	});

	// cellMouseEnd()
	mod.add("cellMouseEnd", [mouse](const CallContext&, const CallArgs&) -> std::uint64_t {
		if (!mouse->initialized)
		{
			return kCellMouseErrorUninitialized;
		}
		mouse->initialized = false;
		mouse->max_connect = 0;
		return kCellOk;
	});

	// cellMouseGetInfo(info)
	mod.add("cellMouseGetInfo", [mouse](const CallContext& ctx,
	                                     const CallArgs& a) -> std::uint64_t {
		if (!mouse->initialized)
		{
			return kCellMouseErrorUninitialized;
		}
		const std::uint32_t ea = static_cast<std::uint32_t>(a.address_at(0));
		if (ea == 0)
		{
			return kCellMouseErrorInvalidParameter;
		}
		return with_memory(ctx, [&](memory::MemorySpace& mem) -> std::uint64_t {
			if (!write_zeroed(mem, ea, kCellMouseInfoSize) ||
			    !device::guest_write_be32(mem, ea + kCellMouseInfoMaxConnect, mouse->max_connect) ||
			    !device::guest_write_be32(mem, ea + kCellMouseInfoNowConnect, 0) ||
			    !device::guest_write_be32(mem, ea + kCellMouseInfoFlags, 0))
			{
				return kCellEfault;
			}
			return kCellOk;
		});
	});

	// cellMouseGetData(port_no, data)
	mod.add("cellMouseGetData", [mouse](const CallContext&, const CallArgs& a) -> std::uint64_t {
		if (!mouse->initialized)
		{
			return kCellMouseErrorUninitialized;
		}
		if (a.u32_at(0) >= kCellMaxMice || a.address_at(1) == 0)
		{
			return kCellMouseErrorInvalidParameter;
		}
		return kCellMouseErrorNoDevice;
	});
}

} // namespace

void register_pad_exports(device::DeviceRegistry& registry, PadSystem& pad)
{
	// The keyboard/mouse state has to outlive this function: the handlers below
	// capture it, and the registry owns the module that stores the handlers.
	auto kb = std::make_shared<KeyboardState>();
	auto mouse = std::make_shared<MouseState>();

	auto make_module = [&](std::string name, bool with_sys_io) {
		auto module = std::make_unique<device::Module>(std::move(name));
		add_pad_exports(*module, pad);
		if (with_sys_io)
		{
			add_kb_exports(*module, kb);
			add_mouse_exports(*module, mouse);
		}
		return module;
	};
	// `cellPad` remains the internal/test-facing name; `sys_io` is the library
	// a guest image actually imports and now carries all three input families.
	registry.register_module(make_module("cellPad", false));
	registry.register_module(make_module("sys_io", true));
}

} // namespace cellforge::pad