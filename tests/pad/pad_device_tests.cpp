#include "pad_device.h"

#include "fnid.h"
#include "guest_memory.h"
#include "devices.h"
#include "emulator.h"

#include <gtest/gtest.h>

#include <array>
#include <memory>

namespace cellforge::pad {
namespace {

using device::CallArgs;
using device::CallContext;
using device::Export;
using device::kCellEfault;
using device::kCellOk;

// A guest scratch area, laid out the way a title would place one.
constexpr std::uint32_t kBase = 0x0010'0000u;

struct Fixture
{
    EmulatedDevices devs;
    memory::MemorySpace mem;
    CallContext ctx{&mem, 0};

    // Calls an export the way the guest would: by name, through the registry.
    bool call(const char* fn, const CallArgs& args, std::uint32_t& out)
    {
        return devs.registry().call("cellPad", fn, args, ctx, out);
    }

    bool call_with(const char* fn, std::initializer_list<std::uint64_t> raw, std::uint32_t& out)
    {
        CallArgs args;
        std::uint32_t i = 0;
        for (const std::uint64_t v : raw)
        {
            args.set(i++, v);
        }
        return call(fn, args, out);
    }

    // Places a guest struct at `ea` and returns a CallArgs tail addressing it.
    static void addr(CallArgs& args, std::uint32_t slot, std::uint32_t ea)
    {
        args.set(slot, ea);
    }
};

TEST(PadDevice, RegistersCellPad) {
    Fixture f;
    EXPECT_EQ(f.devs.module_count(), 29u);
    ASSERT_NE(f.devs.registry().find_module("cellPad"), nullptr);
    EXPECT_EQ(f.devs.registry().find_module("cellPad")->export_count(), 19u);
    ASSERT_NE(f.devs.registry().find_module("sys_io"), nullptr);
    // 19 pad exports plus the 10 keyboard and 4 mouse entry points the model
    // answers through the same `sys_io` library.
    EXPECT_EQ(f.devs.registry().find_module("sys_io")->export_count(), 33u);
}

TEST(PadDevice, SysIoAlsoResolvesKeyboardAndMouseExports) {
    Fixture f;
    for (const char* name : {"cellKbInit",
                             "cellKbEnd",
                             "cellKbClearBuf",
                             "cellKbCnvRawCode",
                             "cellKbGetInfo",
                             "cellKbRead",
                             "cellKbSetCodeType",
                             "cellKbSetLEDStatus",
                             "cellKbSetReadMode",
                             "cellKbGetConfiguration",
                             "cellMouseInit",
                             "cellMouseEnd",
                             "cellMouseGetInfo",
                             "cellMouseGetData"})
    {
        EXPECT_NE(f.devs.registry().find_export("sys_io", name), nullptr) << name;
        EXPECT_EQ(f.devs.registry().find_export("cellPad", name), nullptr) << name;
    }
}

TEST(PadDevice, KeyboardLifecycleRunsThroughSysIo) {
    Fixture f;
    CallArgs args;
    std::uint32_t out = 0;
    args.set(0, 7);
    ASSERT_TRUE(f.devs.registry().call("sys_io", "cellKbInit", args, f.ctx, out));
    EXPECT_EQ(out, kCellOk);
    ASSERT_TRUE(f.devs.registry().call("sys_io", "cellKbEnd", CallArgs{}, f.ctx, out));
    EXPECT_EQ(out, kCellOk);
}

TEST(PadDevice, SysIoLibraryResolvesTheSamePadExports) {
    Fixture f;
    std::uint32_t out = 0;
    CallArgs args;
    args.set(0, 7);
    ASSERT_TRUE(f.devs.registry().call("sys_io", device::generate_fnid("cellPadInit"), args, f.ctx, out));
    EXPECT_EQ(out, kCellOk);
    const Export* name = f.devs.registry().find_export("sys_io", "cellPadGetData");
    ASSERT_NE(name, nullptr);
    EXPECT_EQ(name->fnid, device::generate_fnid("cellPadGetData"));
}

TEST(PadDevice, ExportsResolveByFnidAndByNameToTheSameEntry) {
    Fixture f;
    const Export* e = f.devs.registry().find_export("cellPad", "cellPadGetData");
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->fnid, device::generate_fnid("cellPadGetData"));
    EXPECT_EQ(f.devs.registry().find_export("cellPad", e->fnid), e);
}

TEST(PadDevice, EveryModelledEntryPointIsRegistered) {
    // The 19 the pad model answers. Deliberately not registering
    // cellPadPeriphGetInfo/PeriphGetData/FilterIIRInit is the point: an export
    // that resolves and misbehaves is worse for a title than one that does not
    // resolve at all.
    Fixture f;
    for (const char* name : {"cellPadInit",
                             "cellPadEnd",
                             "cellPadClearBuf",
                             "cellPadGetData",
                             "cellPadGetRawData",
                             "cellPadGetDataExtra",
                             "cellPadSetActDirect",
                             "cellPadGetInfo",
                             "cellPadGetInfo2",
                             "cellPadGetCapabilityInfo",
                             "cellPadSetPortSetting",
                             "cellPadInfoPressMode",
                             "cellPadInfoSensorMode",
                             "cellPadSetPressMode",
                             "cellPadSetSensorMode",
                             "cellPadLddRegisterController",
                             "cellPadLddDataInsert",
                             "cellPadLddGetPortNo",
                             "cellPadLddUnregisterController"})
    {
        EXPECT_NE(f.devs.registry().find_export("cellPad", name), nullptr) << name;
    }
    // And the three it does not.
    for (const char* name : {"cellPadPeriphGetInfo", "cellPadPeriphGetData", "cellPadFilterIIRInit"})
    {
        EXPECT_EQ(f.devs.registry().find_export("cellPad", name), nullptr) << name;
    }
}

TEST(PadDevice, InitTakesOnlyMaxConnectBecauseTheThreadArgumentIsNotGuestState) {
    // The reference signature is `cellPadInit(ppu_thread&, u32 max_connect)`, but
    // the leading `ppu_thread&` is an RPCS3-internal parameter. Counting it as a
    // guest argument would shift max_connect into r4 and every title would see
    // zero.
    Fixture f;
    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadInit", {4u}, result));
    EXPECT_EQ(result, kErrorNone);
    EXPECT_TRUE(f.devs.pad().initialized());
    EXPECT_EQ(f.devs.pad().max_connect(), 4u);
}

TEST(PadDevice, EndIsAnArgumentlessCall) {
    Fixture f;
    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadInit", {2u}, result));
    ASSERT_TRUE(f.call_with("cellPadEnd", {}, result));
    EXPECT_EQ(result, kErrorNone);
    EXPECT_FALSE(f.devs.pad().initialized());
}

TEST(PadDevice, GetDataWritesTheLengthAndSlotsBigEndianIntoGuestMemory) {
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));
    f.devs.pad().press_button(0, Digital2Button::Cross, true);

    CallArgs args;
    args.set(0, 0u);        // port_no
    Fixture::addr(args, 1, kBase);

    std::uint32_t result = 0xdeadbeefu;
    ASSERT_TRUE(f.call("cellPadGetData", args, result));
    EXPECT_EQ(result, kCellOk);

    // len is an s32 at offset 0, and the reported length is kLenChangeDefault.
    std::uint32_t len = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase, len));
    EXPECT_EQ(len, kLenChangeDefault);

    // Slot 1 holds the model's metadata, big-endian in the guest buffer.
    std::uint16_t slot1 = 0;
    ASSERT_TRUE(device::guest_read_be16(f.mem, kBase + 4 + 2, slot1));
    EXPECT_EQ(slot1, static_cast<std::uint16_t>((0x7u << 4) | (kLenChangeDefault / 2)));

    // Cross is bit 6 of Digital2 (pad.h, Digital2Button::Cross = 0x40).
    std::uint16_t digital2 = 0;
    ASSERT_TRUE(device::guest_read_be16(f.mem, kBase + 4 + 2 * kOffsetDigital2, digital2));
    EXPECT_NE(digital2 & 0x0040u, 0u);
}

TEST(PadDevice, GetDataWritesZeroLengthWhenNothingChanged) {
    // The reference assigns `data->len` on every path including the no-change
    // one (cellPad.cpp:364), so the guest sees an explicit 0 rather than a stale
    // length left over from the previous read.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));

    CallArgs args;
    args.set(0, 0u);
    Fixture::addr(args, 1, kBase);

    std::uint32_t result = 0;
    ASSERT_TRUE(f.call("cellPadGetData", args, result));
    ASSERT_EQ(result, kCellOk);
    ASSERT_TRUE(f.call("cellPadGetData", args, result));
    EXPECT_EQ(result, kCellOk);

    std::uint32_t len = 0xffffffffu;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase, len));
    EXPECT_EQ(len, kLenNoChange);
}

TEST(PadDevice, GetDataReportsThePadErrorRatherThanAFaultForABadPort) {
    // `read_data` returns either a pad error or a length code from the same u32.
    // A port error must reach the guest unchanged; treating it as a length would
    // turn NO_DEVICE into a memory fault.
    Fixture f;
    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadInit", {2u}, result));

    CallArgs args;
    args.set(0, 99u);
    Fixture::addr(args, 1, kBase);
    ASSERT_TRUE(f.call("cellPadGetData", args, result));
    EXPECT_EQ(result, kErrorNoDevice);
}

TEST(PadDevice, ANullOutPointerIsInvalidParameterNotAFault) {
    // Every pointer-taking entry point answers INVALID_PARAMETER for a null
    // out-pointer (cellPad.cpp:706, 740, 792, 824, 878, 922, 967, 1016, 1230).
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));

    for (const char* fn : {"cellPadGetData", "cellPadGetRawData", "cellPadGetInfo", "cellPadGetInfo2",
                           "cellPadGetCapabilityInfo", "cellPadSetActDirect",
                           "cellPadLddDataInsert"})
    {
        std::uint32_t result = 0;
        ASSERT_TRUE(f.call_with(fn, {0u, 0u, 0u}, result)) << fn;
        EXPECT_EQ(result, kErrorInvalidParameter) << fn;
    }
}

TEST(PadDevice, GetRawDataValidatesButWritesNothing) {
    // The reference's memcpy is commented out at cellPad.cpp:838.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));

    // Seed the guest buffer so a write would be visible.
    ASSERT_TRUE(device::guest_write_be32(f.mem, kBase, 0x11223344u));

    std::uint32_t result = 0;
    CallArgs args;
    args.set(0, 0u);
    Fixture::addr(args, 1, kBase);
    ASSERT_TRUE(f.call("cellPadGetRawData", args, result));
    EXPECT_EQ(result, kErrorNone);

    std::uint32_t len = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase, len));
    EXPECT_EQ(len, 0x11223344u) << "the guest buffer must come back untouched";
}

TEST(PadDevice, GetInfo2LaysOutTheSevenPortArraysWhereTheStructSays) {
    // CellPadInfo2 is three u32s then four arrays of seven, all big-endian. The
    // offsets are sums of field widths, so a mis-sized array silently shifts the
    // device_type array by a whole port.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(4), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(1, 0xdead));
    ASSERT_EQ(f.devs.pad().set_port_setting(1, kSettingPressOn), kErrorNone);

    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    EXPECT_EQ(result, kCellOk);

    std::uint32_t max_connect = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase, max_connect));
    EXPECT_EQ(max_connect, 4u);

    // device_capability[1] holds the capability of the attached port.
    const std::uint32_t off_cap = 12 + 8 * kPadMaxPortNum;
    std::uint32_t cap1 = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_cap + 4, cap1));
    EXPECT_EQ(cap1, 0xdeadu);

    // port_setting[1] holds the press-on setting.
    const std::uint32_t off_setting = 12 + 4 * kPadMaxPortNum;
    std::uint32_t setting1 = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_setting + 4, setting1));
    EXPECT_EQ(setting1, kSettingPressOn);
}

TEST(PadDevice, GetInfo2ZeroesAJustDisconnectedPortRatherThanLeakingItsIdentity) {
    // The reference `memset`s the whole CellPadInfo2 and then `continue`s past a
    // disconnected port (cellPad.cpp:975, 990-993), so a port that loses its pad
    // reports zeros rather than the capability and type it used to have. Reading
    // the live arrays instead would hand a title an identity for hardware that
    // is no longer there, which is exactly what a hot-unplugged USB pad looks
    // like. The port_setting array is *not* affected: it is reported for every
    // port regardless of connection.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(4), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(1, 0xdeadbeef, 0x1234));

    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    EXPECT_EQ(result, kCellOk);

    std::uint32_t off_setting = 12 + 4 * kPadMaxPortNum;
    std::uint32_t off_cap = 12 + 8 * kPadMaxPortNum;
    std::uint32_t off_type = 12 + 12 * kPadMaxPortNum;

    std::uint32_t type1 = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_type + 4, type1));
    EXPECT_EQ(type1, 0x1234u) << "sanity: the type is visible while attached";

    // The first read after an attach carries the sticky ASSIGN_CHANGES bit, and
    // consumes it: the reference copies port_status and *then* clears the bit
    // (cellPad.cpp:986-988), so a second read of an unchanged port is clean.
    std::uint32_t status1_first = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4, status1_first));
    EXPECT_NE(status1_first & kStatusConnected, 0u);
    EXPECT_NE(status1_first & kStatusAssignChanges, 0u) << "the attach transition is reported once";

    std::uint32_t status1_again = 0xffffffffu;
    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4, status1_again));
    EXPECT_NE(status1_again & kStatusConnected, 0u);
    EXPECT_EQ(status1_again & kStatusAssignChanges, 0u) << "and then the bit is gone";

    f.devs.pad().detach(1);

    // sizeof(CellPadInfo2): three u32s then four arrays of seven.
    constexpr std::uint32_t kSizeCellPadInfo2 = 12 + 4 * 4 * kPadMaxPortNum;

    // Poison the guest buffer so "unset" cannot be mistaken for "left alone".
    for (std::uint32_t off = 0; off < kSizeCellPadInfo2; ++off) {
        ASSERT_TRUE(device::guest_write_u8(f.mem, kBase + off, 0xa5u));
    }

    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    EXPECT_EQ(result, kCellOk);

    std::uint32_t status1 = 0;
    std::uint32_t cap1 = 0xffffffffu;
    std::uint32_t type1_after = 0xffffffffu;
    std::uint32_t setting1 = 0xffffffffu;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4, status1));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_cap + 4, cap1));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_type + 4, type1_after));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_setting + 4, setting1));

    EXPECT_EQ(status1 & kStatusConnected, 0u);
    EXPECT_EQ(cap1, 0u) << "capability of a disconnected port";
    EXPECT_EQ(type1_after, 0u) << "device type of a disconnected port";
    EXPECT_NE(setting1, 0xa5a5a5a5u) << "port_setting is reported even when disconnected";

    // A port that was never occupied stays zero too.
    std::uint32_t cap3 = 0xffffffffu;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + off_cap + 12, cap3));
    EXPECT_EQ(cap3, 0u);
}

TEST(PadDevice, SetActDirectReadsBothMotorsInStructOrder) {
    // CellPadActParam is { u8 motor[2]; u8 reserved[6]; } -- small first.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));

    ASSERT_TRUE(device::guest_write_u8(f.mem, kBase + 0, 0x10u));
    ASSERT_TRUE(device::guest_write_u8(f.mem, kBase + 1, 0x20u));

    std::uint32_t result = 0;
    CallArgs args;
    args.set(0, 0u);
    Fixture::addr(args, 1, kBase);
    ASSERT_TRUE(f.call("cellPadSetActDirect", args, result));
    EXPECT_EQ(result, kErrorNone);

    const auto motors = f.devs.pad().motor(0);
    EXPECT_EQ(motors[0], 0x10u);
    EXPECT_EQ(motors[1], 0x20u);
}

TEST(PadDevice, LddDataInsertReadsAllSixtyFourSlots) {
    // The LDD read path copies out of the inserted buffer verbatim, so reading
    // only the prefix the current setting would report would truncate what the
    // guest handed in.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(4), kErrorNone);

    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadLddRegisterController", {}, result));
    ASSERT_EQ(result, 0u);
    const std::uint32_t handle = result;

    for (std::uint32_t i = 0; i < kPadMaxCodes; ++i)
    {
        ASSERT_TRUE(device::guest_write_be16(f.mem, kBase + 4 + 2 * i,
                                             static_cast<std::uint16_t>(0x1000u + i)));
    }

    CallArgs args;
    args.set(0, handle);
    Fixture::addr(args, 1, kBase);
    ASSERT_TRUE(f.call("cellPadLddDataInsert", args, result));
    EXPECT_EQ(result, kErrorNone);

    // Read it back through the export and compare every slot, including the two
    // the LDD path must not regenerate.
    ASSERT_TRUE(f.call("cellPadGetData", args, result));
    EXPECT_EQ(result, kCellOk);

    for (std::uint32_t i = 0; i < kLenChangeDefault; ++i)
    {
        std::uint16_t slot = 0;
        ASSERT_TRUE(device::guest_read_be16(f.mem, kBase + 4 + 2 * i, slot));
        EXPECT_EQ(slot, static_cast<std::uint16_t>(0x1000u + i)) << "slot " << i;
    }
}

TEST(PadDevice, LddDataInsertRejectsABadHandleBeforeTouchingMemory) {
    // The reference checks the handle range together with the null pointer,
    // before dereferencing (cellPad.cpp:1230). A bad handle must therefore report
    // INVALID_PARAMETER rather than faulting on a pointer it would never read.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(4), kErrorNone);

    std::uint32_t result = 0;
    CallArgs args;
    args.set(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)));
    Fixture::addr(args, 1, memory::MemorySpace::kRamSize - 2u); // out of range
    ASSERT_TRUE(f.call("cellPadLddDataInsert", args, result));
    EXPECT_EQ(result, kErrorInvalidParameter);
}

TEST(PadDevice, GetDataExtraReadsOnceAndClearsTheTwoTrailingSlots) {
    // `get_data_extra` performs the read itself. If the adapter read first, the
    // change would be consumed and the extra read would report no change, so the
    // trailing clears would be written over a no-change buffer.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));
    f.devs.pad().press_button(0, Digital2Button::Square, true);

    // Seed slots 24/25 with junk so the clearing is observable.
    ASSERT_TRUE(device::guest_write_be16(f.mem, kBase + 4 + 2 * 24, 0xdeadu));
    ASSERT_TRUE(device::guest_write_be16(f.mem, kBase + 4 + 2 * 25, 0xbeefu));

    std::uint32_t result = 0;
    CallArgs args;
    args.set(0, 0u);
    // device_type has to sit outside the CellPadData buffer: the buffer starts at
    // kBase and is 132 bytes long, so anything inside it would be overwritten by
    // the slot writes this call performs.
    Fixture::addr(args, 1, kBase + 0x200u);
    Fixture::addr(args, 2, kBase);
    ASSERT_TRUE(f.call("cellPadGetDataExtra", args, result));
    EXPECT_EQ(result, kCellOk);

    std::uint32_t device_type = 0xffffffffu;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 0x200u, device_type));
    EXPECT_EQ(device_type, kDevTypeStandard) << "a BD remote reports as standard";

    std::uint16_t s24 = 1;
    std::uint16_t s25 = 1;
    ASSERT_TRUE(device::guest_read_be16(f.mem, kBase + 4 + 2 * 24, s24));
    ASSERT_TRUE(device::guest_read_be16(f.mem, kBase + 4 + 2 * 25, s25));
    EXPECT_EQ(s24, 0u);
    EXPECT_EQ(s25, 0u);
}

TEST(PadDevice, GetDataExtraToleratesANullDeviceType) {
    // "no error is returned on NULL" (cellPad.cpp:718).
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));

    std::uint32_t result = 0;
    CallArgs args;
    args.set(0, 0u);
    args.set(1, 0u); // device_type
    Fixture::addr(args, 2, kBase);
    ASSERT_TRUE(f.call("cellPadGetDataExtra", args, result));
    EXPECT_EQ(result, kCellOk);
}

TEST(PadDevice, AnExportCalledWithoutAMemorySpaceFaultsRatherThanCrashing) {
    // `CallContext::memory` is optional so scalar-only handlers work with nothing
    // configured, but a handler that does need memory must not dereference null.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));

    CallArgs args;
    args.set(0, 0u);
    Fixture::addr(args, 1, kBase);
    CallContext empty{};
    std::uint32_t result = 0;
    ASSERT_TRUE(f.devs.registry().call("cellPad", "cellPadGetData", args, empty, result));
    EXPECT_EQ(result, kCellEfault);
}

TEST(PadDevice, ScalarExportsWorkWithNoMemoryAtAll) {
    // `CallContext::memory` is optional precisely so a scalar-only export works
    // with nothing configured. InfoPressMode is the sharpest case: it is
    // port-addressed, so on an uninitialised system it answers UNINITIALIZED
    // without ever needing to look at memory.
    Fixture f;
    std::uint32_t result = 0;
    CallArgs args;
    CallContext empty{};
    ASSERT_TRUE(f.devs.registry().call("cellPad", "cellPadInfoPressMode", args, empty, result));
    EXPECT_EQ(result, kErrorUninitialized);
}

TEST(PadDevice, TheSensorResendWindowUsesTheContextClock) {
    // `read_data` takes its clock as a parameter so tests stay deterministic; the
    // export gets it from `CallContext::now_ms` rather than reading one itself.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(2), kErrorNone);
    ASSERT_TRUE(f.devs.pad().attach(0, 0x1234));
    ASSERT_EQ(f.devs.pad().set_port_setting(0, kSettingSensorOn), kErrorNone);

    CallArgs args;
    args.set(0, 0u);
    Fixture::addr(args, 1, kBase);

    std::uint32_t result = 0;
    ASSERT_TRUE(f.call("cellPadGetData", args, result));

    f.ctx.now_ms = 1000;
    ASSERT_TRUE(f.call("cellPadGetData", args, result));
    EXPECT_EQ(result, kCellOk);

    std::uint32_t len = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase, len));
    EXPECT_EQ(len, kLenChangeSensorOn) << "a 1s gap is past the ~10ms resend window";
}

TEST(PadDevice, AnExportWithNoHandlerIsNotDispatchable) {
    // Registration stores whatever handler it is given, including an empty one.
    // `call` has to notice and decline rather than invoke it: an unresolved or
    // unimplemented entry point must look like "no such export", not a throw
    // from std::bad_function_call escaping through the module bridge.
device::DeviceRegistry reg;
    auto mod = std::make_unique<device::Module>("cellPad");
    ASSERT_TRUE(mod->add("cellPadInit", nullptr));
    ASSERT_TRUE(reg.register_module(std::move(mod)));

    // The export is still listed -- registration accepted it.
    ASSERT_NE(reg.find_export("cellPad", "cellPadInit"), nullptr);

    CallArgs args;
    CallContext ctx;
    std::uint32_t result = 0x1234u;
    EXPECT_FALSE(reg.call("cellPad", "cellPadInit", args, ctx, result));
    EXPECT_EQ(result, 0x1234u) << "the handler never ran, so nothing was written";
}

TEST(PadDevice, AnUninitialisedSystemRefusesEveryPortAddressedScalar) {
    // Every port-addressed entry point starts with the same `max_connect == 0`
    // guard, so on a system that has never been initialised they all answer
    // UNINITIALIZED. This pins that shared guard per entry point: a single
    // shared helper or an early-return ordering change would show up here.
    Fixture f;
    std::uint32_t result = 0;
    EXPECT_EQ(f.devs.pad().max_connect(), 0u);

    CallArgs args;
    args.set(0, 0u); // port 0

    for (const char* fn : {"cellPadInfoPressMode", "cellPadInfoSensorMode", "cellPadSetPressMode",
                           "cellPadSetSensorMode"})
    {
        CallArgs a;
        a.set(0, 0u);
        ASSERT_TRUE(f.call(fn, a, result)) << fn << " must be registered";
        EXPECT_EQ(result, kErrorUninitialized) << fn;
    }

    // The buffer-returning calls report the same thing without dereferencing.
    CallArgs get_info;
    Fixture::addr(get_info, 0, kBase);
    ASSERT_TRUE(f.call("cellPadGetInfo", get_info, result));
    EXPECT_EQ(result, kErrorUninitialized);

    CallArgs get_info2;
    Fixture::addr(get_info2, 0, kBase);
    ASSERT_TRUE(f.call("cellPadGetInfo2", get_info2, result));
    EXPECT_EQ(result, kErrorUninitialized);

CallArgs cap_args;
    cap_args.set(0, 0u);
    Fixture::addr(cap_args, 1, kBase);
    ASSERT_TRUE(f.call("cellPadGetCapabilityInfo", cap_args, result));
    EXPECT_EQ(result, kErrorUninitialized);

    // LDD has no port to read, but the data call is port 0.
    CallArgs ldd;
    ldd.set(0, 0u);
    Fixture::addr(ldd, 1, kBase);
    ASSERT_TRUE(f.call("cellPadLddDataInsert", ldd, result));
    EXPECT_EQ(result, kErrorUninitialized);
}

TEST(PadDevice, RegisteringAnLddControllerRaisesAndThenClearsAssignChanges) {
    // cellPadLddRegisterController is one of the two places the reference calls
    // cellPad_NotifyStateChange (cellPad.cpp:1211, and DISCONNECTED at 1286), and
    // notify_state_change returns early when old and new agree on CONNECTED
    // (cellPad.cpp:223-227). So the port goes CONNECTED|ASSIGN_CHANGES exactly
    // once, and the bit is consumed by the first read. Without that guard a pad
    // re-announcing itself would report ASSIGN_CHANGES forever and a title
    // waiting on a change would spin.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(4), kErrorNone);

    std::uint32_t result = 0;
    // The reference returns `not_an_error(handle)` -- the port number *is* the
    // return value (cellPad.cpp:1213), so success is not necessarily zero.
    ASSERT_TRUE(f.call_with("cellPadLddRegisterController", {}, result));
    ASSERT_LT(result, 4u);
    const std::uint32_t port = result;
    EXPECT_EQ(f.devs.pad().ldd_get_port_no(0), port) << "the handle is the port";

    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    std::uint32_t status = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4 * port, status));
    EXPECT_NE(status & kStatusConnected, 0u);
    EXPECT_NE(status & kStatusAssignChanges, 0u) << "the LDD connect transition is reported once";

    // A second controller takes the next free port and raises its own bit.
    ASSERT_TRUE(f.call_with("cellPadLddRegisterController", {}, result));
    ASSERT_LT(result, 4u);
    const std::uint32_t port2 = result;
    EXPECT_NE(port2, port) << "a fresh controller gets a fresh port";

    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4 * port2, status));
    EXPECT_NE(status & kStatusConnected, 0u);
    EXPECT_NE(status & kStatusAssignChanges, 0u) << "the second controller raises its own bit";

    // Both bits are now consumed, so the sequence terminates.
    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4 * port, status));
    EXPECT_EQ(status & kStatusAssignChanges, 0u);
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4 * port2, status));
    EXPECT_EQ(status & kStatusAssignChanges, 0u);
}

TEST(PadDevice, UnregisteringAnLddControllerReportsADisconnectOnce) {
    // The other NotifyStateChange call site (cellPad.cpp:1286): unregistering
    // disconnects the port, which is a real transition and so raises the bit.
    Fixture f;
    ASSERT_EQ(f.devs.pad().init(4), kErrorNone);

    std::uint32_t result = 0;
    ASSERT_TRUE(f.call_with("cellPadLddRegisterController", {}, result));
    ASSERT_LT(result, 4u);
    const std::uint32_t port = result;

    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    ASSERT_TRUE(f.call_with("cellPadLddUnregisterController", {static_cast<std::uint64_t>(port)}, result));
    EXPECT_EQ(result, kCellOk);

    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    std::uint32_t status = 0;
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4 * port, status));
    EXPECT_EQ(status & kStatusConnected, 0u);
    EXPECT_NE(status & kStatusAssignChanges, 0u) << "the disconnect transition is reported once";

    // And consumed, so the port settles.
    ASSERT_TRUE(f.call_with("cellPadGetInfo2", {kBase}, result));
    ASSERT_TRUE(device::guest_read_be32(f.mem, kBase + 12 + 4 * port, status));
    EXPECT_EQ(status & kStatusAssignChanges, 0u);

    // A second unregister has no controller left. The range check passes (the port
    // exists) but the LDD flag is clear, and here the reference answers
    // NO_DEVICE (cellPad.cpp:1282-1283) -- unlike cellPadLddGetPortNo, which
    // answers FATAL for the identical situation.
    ASSERT_TRUE(f.call_with("cellPadLddUnregisterController", {static_cast<std::uint64_t>(port)}, result));
    EXPECT_EQ(result, kErrorNoDevice);

    // The sibling really does disagree, so the distinction is not accidental.
    EXPECT_EQ(f.devs.pad().ldd_get_port_no(static_cast<s32>(port)), kErrorFatal);

    // An out-of-range handle is rejected before any of that.
    ASSERT_TRUE(f.call_with("cellPadLddUnregisterController", {0x7fffffffull}, result));
    EXPECT_EQ(result, kErrorInvalidParameter);
}

TEST(PadDevice, BootExposesTheRegistryToACaller) {
    // The reason this layer exists: `boot_elf` had nowhere to hang a device, so a
    // guest call had no path to the pad model. A caller-supplied instance is now
    // reachable after the boot.
    // A minimal non-ELF is enough to exercise the early-out path.
    std::array<std::uint8_t, 20> elf{};
    elf[0] = 0x7f;
    elf[1] = 'E';
    elf[2] = 'L';
    elf[3] = 'F';

    EmulatedDevices devs;
    const BootResult r = boot_elf(elf.data(), elf.size(), 16, &devs);
    EXPECT_EQ(r.device_modules, 29u);
    EXPECT_NE(devs.registry().find_export("cellPad", "cellPadGetData"), nullptr);
    EXPECT_NE(devs.registry().find_export("sys_io", "cellPadGetData"), nullptr);
}

} // namespace
} // namespace cellforge::pad