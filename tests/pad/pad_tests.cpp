#include <gtest/gtest.h>

#include "pad.h"

namespace cellforge::pad {
namespace {

// A one-port system with a plain controller attached, which is the baseline
// most of these start from. A plain helper rather than a gtest fixture, since
// these tests instantiate it by hand rather than through TEST_F.
struct Fixture {
    Fixture()
    {
        if (pad.init(4) != kErrorNone) {
            ADD_FAILURE() << "init failed";
        }
        if (!pad.attach(0, kCapabilityPs3Conformity)) {
            ADD_FAILURE() << "attach failed";
        }
    }

    PadSystem pad;
};

// ---------------------------------------------------------------------------
// Lifecycle: cellPadInit / cellPadEnd
// ---------------------------------------------------------------------------

TEST(PadLifecycle, InitRejectsZeroAndAboveThePadLimit) {
    PadSystem pad;
    EXPECT_EQ(pad.init(0), kErrorInvalidParameter);
    EXPECT_EQ(pad.init(kCellMaxPads + 1), kErrorInvalidParameter);
    EXPECT_EQ(pad.init(kCellMaxPads), kErrorNone);
}

TEST(PadLifecycle, AlreadyInitializedBeatsAnInvalidArgument) {
    // cellPadInit tests max_connect before validating it, so a second call with
    // a nonsense port count is still "already initialized" and not a parameter
    // error. This ordering is what a caller sees, so it is pinned.
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    EXPECT_EQ(pad.init(0), kErrorAlreadyInitialized);
    EXPECT_EQ(pad.init(kCellMaxPads + 1), kErrorAlreadyInitialized);
    EXPECT_EQ(pad.max_connect(), 4);
}

TEST(PadLifecycle, InitLeavesEveryPortSettingOff) {
    PadSystem pad;
    ASSERT_EQ(pad.init(kPadMaxPortNum), kErrorNone);
    for (u32 port = 0; port < kPadMaxPortNum; ++port) {
        EXPECT_EQ(pad.port_setting(port), kSettingPressOff | kSettingSensorOff);
    }
}

TEST(PadLifecycle, EndIsNotIdempotentAndReportsIt) {
    PadSystem pad;
    EXPECT_EQ(pad.end(), kErrorUninitialized);
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.end(), kErrorNone);
    EXPECT_EQ(pad.end(), kErrorUninitialized);
    EXPECT_FALSE(pad.initialized());
}

TEST(PadLifecycle, ReinitAfterEndIsAllowed) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_EQ(pad.end(), kErrorNone);
    EXPECT_EQ(pad.init(3), kErrorNone);
    EXPECT_EQ(pad.max_connect(), 3);
}

// ---------------------------------------------------------------------------
// The shared port prologue and its ordering
// ---------------------------------------------------------------------------

TEST(PadPortChecks, UninitializedBeatsAnOutOfRangePort) {
    // The initialization test runs before the range test, so a fresh system
    // answers UNINITIALIZED even for a port that could never be valid.
    PadSystem pad;
    EXPECT_EQ(pad.check_port(0), kErrorUninitialized);
    EXPECT_EQ(pad.check_port(kCellMaxPads), kErrorUninitialized);
    EXPECT_EQ(pad.read_data(999, 0), kErrorUninitialized);
}

TEST(PadPortChecks, OutOfRangeBeatsUnconnected) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    // Port 4 is a valid pad number but past the clamped range of 4.
    EXPECT_EQ(pad.check_port(kCellMaxPads), kErrorInvalidParameter);
    EXPECT_EQ(pad.check_port(4), kErrorNoDevice);
    EXPECT_EQ(pad.check_port(3), kErrorNoDevice); // in range, nothing attached
}

TEST(PadPortChecks, FakePadIsTreatedAsNoDevice) {
    // A fake pad exists so usbd/gem/move can capture input without it also
    // answering as a pad, so every port-addressed call reports NO_DEVICE for it
    // even though it is attached and its reported status says connected.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    ASSERT_EQ(pad.check_port(0), kErrorNone);

    pad.set_fake(0, true);
    EXPECT_EQ(pad.check_port(0), kErrorNoDevice);
    EXPECT_EQ(pad.read_data(0, 0), kErrorNoDevice);
    EXPECT_EQ(pad.clear_buf(0), kErrorNoDevice);
    EXPECT_EQ(pad.info_press_mode(0), kErrorNoDevice);
    std::array<u32, kPadMaxCapabilityInfo> info;
    EXPECT_EQ(pad.get_capability_info(0, info), kErrorNoDevice);

    // The connection itself is untouched; only the pad-facing calls refuse it.
    EXPECT_NE(pad.reported(0).port_status & kStatusConnected, 0u);

    pad.set_fake(0, false);
    EXPECT_EQ(pad.check_port(0), kErrorNone);
}

TEST(PadPortChecks, DisconnectTakesThePortOutOfService) {
    Fixture f;
    ASSERT_EQ(f.pad.check_port(0), kErrorNone);
    f.pad.detach(0);
    EXPECT_EQ(f.pad.check_port(0), kErrorNoDevice);
    EXPECT_EQ(f.pad.read_data(0, 0), kErrorNoDevice);
}

// ---------------------------------------------------------------------------
// Connection reporting, and the two ways a query disagrees about ASSIGN_CHANGES
// ---------------------------------------------------------------------------

TEST(PadConnect, AttachRaisesAssignChanges) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    ASSERT_TRUE(pad.attach(2, kCapabilityPs3Conformity));
    EXPECT_NE(pad.reported(2).port_status & kStatusAssignChanges, 0u);
    EXPECT_NE(pad.reported(2).port_status & kStatusConnected, 0u);
}

TEST(PadConnect, ReattachingTheSameStatusRaisesNothing) {
    // The reference ignores a status report that does not move the CONNECTED
    // bit, so a redundant notification cannot keep re-arming ASSIGN_CHANGES.
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    u32 ps, nc, si;
    std::array<u32, kPadMaxPortNum> status, setting, cap, type;
    ASSERT_EQ(pad.get_info2(ps, nc, si, status, setting, cap, type), kErrorNone);
    ASSERT_NE(status[0] & kStatusAssignChanges, 0u);

    EXPECT_FALSE(pad.attach(0, kCapabilityPs3Conformity));
    ASSERT_EQ(pad.get_info2(ps, nc, si, status, setting, cap, type), kErrorNone);
    EXPECT_EQ(status[0] & kStatusAssignChanges, 0u);
}

TEST(PadConnect, NotificationsPastTheClampedRangeAreDropped) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    // Port 4 is inside kCellMaxPads but outside the clamped range.
    EXPECT_FALSE(pad.attach(4, kCapabilityPs3Conformity));
    EXPECT_EQ(pad.reported(4).port_status, kStatusDisconnected);
}

TEST(PadConnect, ARejectedAttachLeavesThePortUnconfigured) {
    // The range check runs before anything is written, so a port beyond the
    // clamped range is not left half-described.
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    EXPECT_FALSE(pad.attach(4, kCapabilityPs3Conformity, kDevTypeBdRemocon, kPclassTypeGuitar, 1, 2));
    EXPECT_EQ(pad.check_port(4), kErrorNoDevice);

    // A redundant notification for a connected port is also refused whole.
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    const u32 cap_before = pad.reported(0).device_capability;
    EXPECT_FALSE(pad.attach(0, kCapabilityActuator));
    EXPECT_EQ(pad.reported(0).device_capability, cap_before);
}

TEST(PadConnect, GetInfoNeverShowsAssignChangesButGetInfo2Does) {
    // The two queries differ in a way a game can observe. GetInfo clears the
    // sticky bit *before* copying, so it is never visible there; GetInfo2
    // copies first, so it appears once and then is gone.
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));

    u32 max_connect, now_connect, system_info;
    std::array<u16, kCellMaxPads> vendor, product;
    std::array<u8, kCellMaxPads> status;
    ASSERT_EQ(pad.get_info(max_connect, now_connect, system_info, vendor, product, status),
              kErrorNone);
    EXPECT_EQ(status[0] & kStatusAssignChanges, 0u);
    EXPECT_EQ(now_connect, 1u);

    // GetInfo already consumed the bit, so GetInfo2 does not see it either.
    std::array<u32, kPadMaxPortNum> ps, setting, cap, type;
    ASSERT_EQ(pad.get_info2(max_connect, now_connect, system_info, ps, setting, cap, type),
              kErrorNone);
    EXPECT_EQ(ps[0] & kStatusAssignChanges, 0u);
}

TEST(PadConnect, GetInfo2ShowsAssignChangesOnceThenClearsIt) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    ASSERT_TRUE(pad.attach(1, kCapabilityPs3Conformity));

    u32 max_connect, now_connect, system_info;
    std::array<u32, kPadMaxPortNum> ps, setting, cap, type;
    ASSERT_EQ(pad.get_info2(max_connect, now_connect, system_info, ps, setting, cap, type),
              kErrorNone);
    EXPECT_NE(ps[1] & kStatusAssignChanges, 0u);

    ASSERT_EQ(pad.get_info2(max_connect, now_connect, system_info, ps, setting, cap, type),
              kErrorNone);
    EXPECT_EQ(ps[1] & kStatusAssignChanges, 0u);
    // The connection itself survives both clears.
    EXPECT_NE(ps[1] & kStatusConnected, 0u);
}

TEST(PadConnect, GetInfoReportsUnclampedMaxConnectAndGetInfo2Clamps) {
    // cellPadInit accepts up to kCellMaxPads, but only kPadMaxPortNum ports
    // carry per-port state, so the two info calls disagree about the count.
    PadSystem pad;
    ASSERT_EQ(pad.init(kCellMaxPads), kErrorNone);
    EXPECT_EQ(pad.max_connect_clamped(), kPadMaxPortNum);

    u32 max_connect, now_connect, system_info;
    std::array<u16, kCellMaxPads> vendor, product;
    std::array<u8, kCellMaxPads> status;
    ASSERT_EQ(pad.get_info(max_connect, now_connect, system_info, vendor, product, status),
              kErrorNone);
    EXPECT_EQ(max_connect, kCellMaxPads);

    std::array<u32, kPadMaxPortNum> ps, setting, cap, type;
    ASSERT_EQ(pad.get_info2(max_connect, now_connect, system_info, ps, setting, cap, type),
              kErrorNone);
    EXPECT_EQ(max_connect, kPadMaxPortNum);
}

TEST(PadConnect, InfoCountsOnlyConnectedPortsInsideTheClampedRange) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    ASSERT_TRUE(pad.attach(2, kCapabilityPs3Conformity));

    u32 max_connect, now_connect, system_info;
    std::array<u16, kCellMaxPads> vendor, product;
    std::array<u8, kCellMaxPads> status;
    ASSERT_EQ(pad.get_info(max_connect, now_connect, system_info, vendor, product, status),
              kErrorNone);
    EXPECT_EQ(now_connect, 2u);
    EXPECT_EQ(vendor[1], 0u);
}

TEST(PadConnect, InfoCarriesVendorAndProductForConnectedPortsOnly) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity, kDevTypeStandard, kPclassTypeStandard,
                           0x054c, 0x0268));
    ASSERT_TRUE(pad.attach(1, kCapabilityPs3Conformity, kDevTypeStandard, kPclassTypeStandard, 1, 2));

    u32 max_connect, now_connect, system_info;
    std::array<u16, kCellMaxPads> vendor, product;
    std::array<u8, kCellMaxPads> status;
    ASSERT_EQ(pad.get_info(max_connect, now_connect, system_info, vendor, product, status),
              kErrorNone);
    EXPECT_EQ(vendor[0], 0x054c);
    EXPECT_EQ(product[0], 0x0268);
    EXPECT_EQ(vendor[1], 1u);
    EXPECT_EQ(product[1], 2u);
}

// ---------------------------------------------------------------------------
// Port settings
// ---------------------------------------------------------------------------

TEST(PadPortSetting, InitResetsSettingsToOff) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_EQ(pad.set_port_setting(0, kSettingPressOn | kSettingSensorOn), kErrorNone);
    ASSERT_EQ(pad.end(), kErrorNone);
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), 0u);
}

TEST(PadPortSetting, SetPortSettingAppliesTheWholeMask) {
    // The argument is the desired setting, not a delta: both bits are set or
    // cleared from it, so asking for sensor-off also turns press off. This is
    // the contrast with set_press_mode, which touches only its own bit.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_EQ(pad.set_port_setting(0, kSettingPressOn | kSettingSensorOn), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), kSettingPressOn | kSettingSensorOn);

    // A zero mask means both off, not "leave press alone".
    ASSERT_EQ(pad.set_port_setting(0, kSettingSensorOff), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), 0u);

    ASSERT_EQ(pad.set_port_setting(0, kSettingSensorOn), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), kSettingSensorOn);
}

TEST(PadPortSetting, SetPortSettingLeavesOtherPortsAlone) {
    PadSystem pad;
    ASSERT_EQ(pad.init(3), kErrorNone);
    ASSERT_EQ(pad.set_port_setting(0, kSettingPressOn), kErrorNone);
    EXPECT_EQ(pad.port_setting(1), 0u);
    EXPECT_EQ(pad.port_setting(2), 0u);
}

TEST(PadPortSetting, SetPortSettingDiscardsBitsItDoesNotOwn) {
    // The reference ORs/ANDs only the press and sensor bits, so anything else a
    // caller passes is dropped rather than stored.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_EQ(pad.set_port_setting(0, 0xffffffffu), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), kSettingPressOn | kSettingSensorOn);
}

TEST(PadPortSetting, SetPortSettingSucceedsPastThePortLimit) {
    // "CELL_PAD_ERROR_NO_DEVICE is not returned in this case": a port beyond the
    // setting range is a silent success, not a missing device.
    PadSystem pad;
    ASSERT_EQ(pad.init(kPadMaxPortNum), kErrorNone);
    EXPECT_EQ(pad.set_port_setting(kPadMaxPortNum, kSettingPressOn), kErrorNone);
    EXPECT_EQ(pad.set_port_setting(kCellMaxPads, kSettingPressOn), kErrorInvalidParameter);
}

TEST(PadPortSetting, SetPortSettingIgnoresPortCapability) {
    // A pad that cannot do press mode is still told to, and is told so
    // successfully. This is the difference from set_press_mode.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity)); // no press mode bit
    EXPECT_EQ(pad.set_port_setting(0, kSettingPressOn), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), kSettingPressOn);
}

TEST(PadPortSetting, UninitializedBeatsAnOutOfRangePort) {
    PadSystem pad;
    EXPECT_EQ(pad.set_port_setting(0, kSettingPressOn), kErrorUninitialized);
    EXPECT_EQ(pad.set_port_setting(kCellMaxPads, kSettingPressOn), kErrorUninitialized);
}

// ---------------------------------------------------------------------------
// Press and sensor mode transitions
// ---------------------------------------------------------------------------

TEST(PadMode, SetPressModeRejectsAPadWithoutTheCapability) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    EXPECT_EQ(pad.set_press_mode(0, 1), kErrorUnsupportedGamepad);
    // The rejected request left the setting alone.
    EXPECT_EQ(pad.port_setting(0), 0u);
}

TEST(PadMode, SetPressModeSucceedsOnAPadWithTheCapability) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityPressMode));
    EXPECT_EQ(pad.set_press_mode(0, 1), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), kSettingPressOn);
    EXPECT_EQ(pad.set_press_mode(0, 0), kErrorNone);
    EXPECT_EQ(pad.port_setting(0), 0u);
}

TEST(PadMode, SetSensorModeRejectsAPadWithoutTheCapability) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPressMode)); // press but not sensor
    EXPECT_EQ(pad.set_sensor_mode(0, 1), kErrorUnsupportedGamepad);
    EXPECT_EQ(pad.port_setting(0), 0u);
}

TEST(PadMode, ModeAboveOneIsAParameterError) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPressMode | kCapabilitySensorMode));
    EXPECT_EQ(pad.set_press_mode(0, 2), kErrorInvalidParameter);
    EXPECT_EQ(pad.set_sensor_mode(0, 2), kErrorInvalidParameter);
}

TEST(PadMode, PortLimitBeatsTheCapabilityCheck) {
    // Both mode setters return success for a port past the setting range
    // *before* looking at what is plugged into it, so an unconnected port there
    // is not an unsupported gamepad.
    PadSystem pad;
    ASSERT_EQ(pad.init(kPadMaxPortNum), kErrorNone);
    EXPECT_EQ(pad.set_press_mode(kPadMaxPortNum, 1), kErrorNone);
    EXPECT_EQ(pad.set_sensor_mode(kPadMaxPortNum, 1), kErrorNone);
}

TEST(PadMode, OutOfRangePortBeatsTheModeArgument) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    // The port test and the mode test are one condition upstream, so an invalid
    // port with an invalid mode is still reported as a parameter error.
    EXPECT_EQ(pad.set_press_mode(kCellMaxPads, 5), kErrorInvalidParameter);
}

TEST(PadMode, InfoReturnsCapabilityAsAValueNotAnError) {
    // cellPadInfoPressMode reports 1 or 0 through the return value, so 0 must
    // not be confused with a failure.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPressMode));
    EXPECT_EQ(pad.info_press_mode(0), 1u);
    EXPECT_EQ(pad.info_sensor_mode(0), 0u);

    ASSERT_TRUE(pad.attach(1, kCapabilitySensorMode));
    EXPECT_EQ(pad.info_press_mode(1), 0u);
    EXPECT_EQ(pad.info_sensor_mode(1), 1u);
}

TEST(PadMode, InfoStillReportsThePrologueErrors) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.info_press_mode(0), kErrorNoDevice);
    EXPECT_EQ(pad.info_press_mode(kCellMaxPads), kErrorInvalidParameter);
    EXPECT_EQ(pad.info_sensor_mode(4), kErrorNoDevice);
}

// ---------------------------------------------------------------------------
// The reported buffer layout
// ---------------------------------------------------------------------------

TEST(PadData, FirstReadAlwaysReports) {
    // m_buffer_cleared starts true, so a system that has just been initialised
    // reports on its first read even with nothing pressed.
    Fixture f;
    EXPECT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
}

TEST(PadData, UnchangedReadReportsNoChange) {
    Fixture f;
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    EXPECT_EQ(f.pad.read_data(0, 1), kLenNoChange);
    EXPECT_EQ(f.pad.read_data(0, 2), kLenNoChange);
}

TEST(PadData, MetadataWordEncodesTheDefaultLengthInHalves) {
    Fixture f;
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    // Slot 0 is always zero and slot 1 carries 0x7 in bits 7-4 plus the length
    // halved, so 8 becomes 4.
    EXPECT_EQ(f.pad.out_data(0)[0], 0u);
    EXPECT_EQ(f.pad.out_data(0)[1], 0x74u);
}

TEST(PadData, MetadataWordEncodesThePressLengthInHalves) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityPressMode));
    ASSERT_EQ(pad.set_press_mode(0, 1), kErrorNone);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangePressOn);
    // 20 halves to 10, so the metadata word is 0x7a.
    EXPECT_EQ(pad.out_data(0)[1], 0x7au);
}

TEST(PadData, MetadataWordEncodesTheSensorLengthInHalves) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilitySensorMode));
    ASSERT_EQ(pad.set_sensor_mode(0, 1), kErrorNone);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangeSensorOn);
    // 24 halves to 12, so the metadata word is 0x7c.
    EXPECT_EQ(pad.out_data(0)[1], 0x7cu);
}

TEST(PadData, PressOffZeroesThePressureSlots) {
    Fixture f;
    f.pad.press_button(0, Digital2Button::Square, true, 0xff);
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    // The digital bit is within the first eight slots...
    EXPECT_EQ(f.pad.out_data(0)[kOffsetDigital2] & 0x0080u, 0x0080u);
    // ...but the pressure slot at 15 is past the default length, so it is zero
    // even though the internal state holds it.
    EXPECT_EQ(f.pad.state(0)[kOffsetPressSquare], 0xff);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetPressSquare], 0u);
}

TEST(PadData, PressOnCarriesThePressureSlotsThrough) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityPressMode));
    ASSERT_EQ(pad.set_press_mode(0, 1), kErrorNone);
    pad.press_button(0, Digital2Button::Square, true, 0xff);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangePressOn);
    EXPECT_EQ(pad.out_data(0)[kOffsetDigital2] & 0x0080u, 0x0080u);
    EXPECT_EQ(pad.out_data(0)[kOffsetPressSquare], 0xff);
}

TEST(PadData, SensorSlotsStayZeroUnlessSensorsAreOn) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilitySensorMode));
    pad.set_sensor(0, Sensor::X, 600);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangeDefault);
    // With sensors off the sensor loop never runs, so the internal buffer keeps
    // the zero it was created with even though the host is reporting 600.
    EXPECT_EQ(pad.state(0)[kOffsetSensorX], 0u);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorX], 0u);

    ASSERT_EQ(pad.set_sensor_mode(0, 1), kErrorNone);
    ASSERT_EQ(pad.read_data(0, 10), kLenChangeSensorOn);
    // Now the loop runs and the host value lands in the buffer.
    EXPECT_EQ(pad.state(0)[kOffsetSensorX], 600u);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorX], 600u);
}

TEST(PadData, SensorsRestAtTheOneGravityReading) {
    // A controller's sensor input list starts at the resting reading, with 1G
    // taken off Y (512 - 113 = 399), so the first read with sensors on reports
    // that rather than zero.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilitySensorMode));
    ASSERT_EQ(pad.set_sensor_mode(0, 1), kErrorNone);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangeSensorOn);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorX], kDefaultMotionX);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorY], kDefaultMotionY);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorZ], kDefaultMotionZ);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorG], kDefaultMotionG);
}

TEST(PadData, NoChangeReadLeavesTheBufferAlone) {
    Fixture f;
    f.pad.press_button(0, Digital1Button::Start, true);
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    const auto snapshot = f.pad.out_data(0);
    ASSERT_EQ(f.pad.read_data(0, 1), kLenNoChange);
    EXPECT_EQ(f.pad.out_data(0), snapshot);
}

// ---------------------------------------------------------------------------
// Button routing: the two digital words
// ---------------------------------------------------------------------------

TEST(PadButtons, Digital1AndDigital2BitsDoNotCollide) {
    // The two words reuse the same bit values -- Select is 0x01 in word 1 and
    // L2 is 0x01 in word 2 -- so a press in one must not show up in the other.
    Fixture f;
    f.pad.press_button(0, Digital1Button::Select, true);
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetDigital1] & 0x0001u, 0x0001u);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetDigital2] & 0x0001u, 0u);
}

TEST(PadButtons, Digital1StartHasNoPressureSlot) {
    Fixture f;
    f.pad.press_button(0, Digital1Button::Start, true, 0xff);
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetDigital1] & 0x0008u, 0x0008u);
    // Start is listed as a non-pressure button upstream, so the value is
    // dropped rather than stored somewhere.
    for (u32 i = kOffsetPressRight; i <= kOffsetPressR2; ++i) {
        EXPECT_EQ(f.pad.state(0)[i], 0u) << "slot " << i;
    }
}

TEST(PadButtons, DpadPressesCarryPressure) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityPressMode));
    ASSERT_EQ(pad.set_press_mode(0, 1), kErrorNone);
    pad.press_button(0, Digital1Button::Up, true, 0x40);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangePressOn);
    EXPECT_EQ(pad.out_data(0)[kOffsetDigital1] & 0x0010u, 0x0010u);
    EXPECT_EQ(pad.out_data(0)[kOffsetPressUp], 0x40);
}

TEST(PadButtons, EveryDigital2ButtonMapsToItsOwnBit) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityPressMode));
    ASSERT_EQ(pad.set_press_mode(0, 1), kErrorNone);

    struct Case {
        Digital2Button button;
        u32 bit;
    };
    const Case cases[] = {
        {Digital2Button::L2, 0x0001}, {Digital2Button::R2, 0x0002}, {Digital2Button::L1, 0x0004},
        {Digital2Button::R1, 0x0008}, {Digital2Button::Triangle, 0x0010},
        {Digital2Button::Circle, 0x0020}, {Digital2Button::Cross, 0x0040},
        {Digital2Button::Square, 0x0080},
    };
    for (const Case& c : cases) {
        pad.press_button(0, c.button, true);
    }
    ASSERT_EQ(pad.read_data(0, 0), kLenChangePressOn);
    const u16 word2 = pad.out_data(0)[kOffsetDigital2];
    for (const Case& c : cases) {
        EXPECT_EQ(word2 & c.bit, c.bit);
    }
    EXPECT_EQ(word2, 0x00ffu);
}

TEST(PadButtons, ReleasingClearsTheBitAndThePressure) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityPressMode));
    ASSERT_EQ(pad.set_press_mode(0, 1), kErrorNone);
    pad.press_button(0, Digital2Button::R1, true, 0xff);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangePressOn);
    ASSERT_EQ(pad.out_data(0)[kOffsetPressR1], 0xff);

    pad.press_button(0, Digital2Button::R1, false, 0);
    ASSERT_EQ(pad.read_data(0, 10), kLenChangePressOn);
    EXPECT_EQ(pad.out_data(0)[kOffsetDigital2] & 0x0008u, 0u);
    EXPECT_EQ(pad.out_data(0)[kOffsetPressR1], 0u);
}

TEST(PadButtons, AChangeMadeAndUndoneIsNotAChange) {
    // Input is applied at read time, so a press and release that both happen
    // between two reads leaves nothing to report. The reference gets this by
    // comparing the live host input against the state as it stood at read time.
    Fixture f;
    // The first read consumes the initial cleared flag, so the reads after it
    // only report genuine changes.
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    f.pad.press_button(0, Digital1Button::Start, true);
    f.pad.press_button(0, Digital1Button::Start, false);
    EXPECT_EQ(f.pad.read_data(0, 1), kLenNoChange);
}

TEST(PadButtons, SticksAreAlwaysApplied) {
    Fixture f;
    f.pad.set_stick(0, Stick::LeftX, 200);
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogLeftX], 200u);
    // The untouched sticks sit at the neutral value their input list starts
    // with, and sticks are applied whether or not press mode is on.
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogLeftY], kAnalogCenter);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogRightX], kAnalogCenter);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogRightY], kAnalogCenter);
}

TEST(PadButtons, StickIndexCoversAllFourAxes) {
    Fixture f;
    f.pad.set_stick(0, Stick::LeftY, 10);
    f.pad.set_stick(0, Stick::RightX, 20);
    f.pad.set_stick(0, Stick::RightY, 30);
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogLeftY], 10u);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogRightX], 20u);
    EXPECT_EQ(f.pad.out_data(0)[kOffsetAnalogRightY], 30u);
}

// ---------------------------------------------------------------------------
// The sensor resend window
// ---------------------------------------------------------------------------

TEST(PadSensor, ReportsOnTheResendWindowEvenWhenIdle) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilitySensorMode));
    ASSERT_EQ(pad.set_sensor_mode(0, 1), kErrorNone);

    // First read reports because the buffer starts cleared.
    EXPECT_EQ(pad.read_data(0, 1000), kLenChangeSensorOn);
    // Inside the window nothing new is reported.
    EXPECT_EQ(pad.read_data(0, 1005), kLenNoChange);
    EXPECT_EQ(pad.read_data(0, 1009), kLenNoChange);
    // At the window the reference re-reports anyway.
    EXPECT_EQ(pad.read_data(0, 1010), kLenChangeSensorOn);
    EXPECT_EQ(pad.read_data(0, 1015), kLenNoChange);
    EXPECT_EQ(pad.read_data(0, 1020), kLenChangeSensorOn);
}

TEST(PadSensor, AChangeReportsImmediatelyInsideTheWindow) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilitySensorMode));
    ASSERT_EQ(pad.set_sensor_mode(0, 1), kErrorNone);

    ASSERT_EQ(pad.read_data(0, 0), kLenChangeSensorOn);
    ASSERT_EQ(pad.read_data(0, 1), kLenNoChange);
    pad.set_sensor(0, Sensor::X, 700);
    EXPECT_EQ(pad.read_data(0, 2), kLenChangeSensorOn);
    EXPECT_EQ(pad.out_data(0)[kOffsetSensorX], 700u);
}

TEST(PadSensor, NoResendWindowWithoutSensorsOn) {
    Fixture f;
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    // Well past the window, but with sensors off nothing is re-reported.
    EXPECT_EQ(f.pad.read_data(0, 100000), kLenNoChange);
}

TEST(PadSensor, InterceptedSystemReportsNothing) {
    // While the system is intercepted the reference returns no change without
    // consulting the port at all, so even a change is swallowed.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    pad.set_system_info(kSysInfoIntercepted);
    pad.press_button(0, Digital1Button::Start, true);
    EXPECT_EQ(pad.read_data(0, 0), kLenNoChange);
    EXPECT_EQ(pad.data_len(0), kLenNoChange);
}

// ---------------------------------------------------------------------------
// Clear buffer
// ---------------------------------------------------------------------------

TEST(PadClear, RestoresNeutralSticksAndMotion) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    pad.press_button(0, Digital1Button::Start, true);
    pad.set_stick(0, Stick::LeftX, 255);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangeDefault);

    ASSERT_EQ(pad.clear_buf(0), kErrorNone);
    const auto& s = pad.state(0);
    // A cleared buffer is not all zeros: sticks rest at 128 and the
    // accelerometer rests with 1G on Y, which is 512 - 113.
    EXPECT_EQ(s[kOffsetAnalogLeftX], kAnalogCenter);
    EXPECT_EQ(s[kOffsetAnalogLeftY], kAnalogCenter);
    EXPECT_EQ(s[kOffsetAnalogRightX], kAnalogCenter);
    EXPECT_EQ(s[kOffsetAnalogRightY], kAnalogCenter);
    EXPECT_EQ(s[kOffsetSensorX], kDefaultMotionX);
    EXPECT_EQ(s[kOffsetSensorY], kDefaultMotionY);
    EXPECT_EQ(s[kOffsetSensorZ], kDefaultMotionZ);
    EXPECT_EQ(s[kOffsetSensorG], kDefaultMotionG);
    EXPECT_EQ(s[kOffsetDigital1], 0u);
}

TEST(PadClear, ForcesTheNextReadToReport) {
    Fixture f;
    ASSERT_EQ(f.pad.read_data(0, 0), kLenChangeDefault);
    ASSERT_EQ(f.pad.read_data(0, 1), kLenNoChange);
    ASSERT_EQ(f.pad.clear_buf(0), kErrorNone);
    EXPECT_EQ(f.pad.read_data(0, 2), kLenChangeDefault);
}

TEST(PadClear, FollowsTheSamePortChecks) {
    PadSystem pad;
    EXPECT_EQ(pad.clear_buf(0), kErrorUninitialized);
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.clear_buf(0), kErrorNoDevice);
    EXPECT_EQ(pad.clear_buf(kCellMaxPads), kErrorInvalidParameter);
}

// ---------------------------------------------------------------------------
// Actuators, capability info, raw data and the BD extra
// ---------------------------------------------------------------------------

TEST(PadActuator, RejectsAPadWithoutTheCapability) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    const std::array<u8, kPadActuatorMax> motors = {0x10, 0x20};
    EXPECT_EQ(pad.set_act_direct(0, motors), kErrorUnsupportedGamepad);
    EXPECT_EQ(pad.motor(0), (std::array<u8, kPadActuatorMax>{0, 0}));
}

TEST(PadActuator, StoresBothMotorsInStructOrder) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity | kCapabilityActuator));
    const std::array<u8, kPadActuatorMax> motors = {0x10, 0x20};
    ASSERT_EQ(pad.set_act_direct(0, motors), kErrorNone);
    EXPECT_EQ(pad.motor(0), motors);
}

TEST(PadCapabilityInfo, InfoZeroIsTheCapabilityMask) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    const u32 caps = kCapabilityPs3Conformity | kCapabilityPressMode | kCapabilitySensorMode;
    ASSERT_TRUE(pad.attach(0, caps));

    std::array<u32, kPadMaxCapabilityInfo> info;
    ASSERT_EQ(pad.get_capability_info(0, info), kErrorNone);
    EXPECT_EQ(info[0], caps);
    for (size_t i = 1; i < info.size(); ++i) {
        EXPECT_EQ(info[i], 0u) << "info[" << i << "]";
    }
}

TEST(PadRawData, SucceedsButWritesNothing) {
    // The reference's memcpy is commented out, so a successful call leaves the
    // caller's buffer exactly as it was.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    pad.press_button(0, Digital1Button::Start, true);
    ASSERT_EQ(pad.read_data(0, 0), kLenChangeDefault);
    const auto before = pad.out_data(0);
    ASSERT_EQ(pad.get_raw_data(0), kErrorNone);
    EXPECT_EQ(pad.out_data(0), before);
}

TEST(PadRawData, StillRunsThePortChecks) {
    PadSystem pad;
    EXPECT_EQ(pad.get_raw_data(0), kErrorUninitialized);
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.get_raw_data(0), kErrorNoDevice);
    EXPECT_EQ(pad.get_raw_data(kCellMaxPads), kErrorInvalidParameter);
}

TEST(PadDataExtra, ClearsTheTwoTrailingSlots) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, kCapabilityPs3Conformity));
    pad.press_button(0, Digital1Button::Start, true);
    ASSERT_EQ(pad.get_data_extra(0, 0), kErrorNone);
    EXPECT_EQ(pad.out_data(0)[24], 0u);
    EXPECT_EQ(pad.out_data(0)[25], 0u);
    // The read underneath still happened.
    EXPECT_EQ(pad.out_data(0)[kOffsetDigital1] & 0x0008u, 0x0008u);
}

TEST(PadDataExtra, PropagatesTheReadError) {
    PadSystem pad;
    EXPECT_EQ(pad.get_data_extra(0, 0), kErrorUninitialized);
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.get_data_extra(0, 0), kErrorNoDevice);
}

// ---------------------------------------------------------------------------
// The LDD path
// ---------------------------------------------------------------------------

TEST(PadLdd, RegisterReturnsThePortItTook) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    EXPECT_EQ(pad.ldd_register_controller(), 0u);
    EXPECT_EQ(pad.ldd_register_controller(), 1u);
}

TEST(PadLdd, RegisterFillsEveryPortThenReportsTooMany) {
    PadSystem pad;
    ASSERT_EQ(pad.init(4), kErrorNone);
    for (u32 i = 0; i < 4; ++i) {
        EXPECT_EQ(pad.ldd_register_controller(), i);
    }
    EXPECT_EQ(pad.ldd_register_controller(), kErrorTooManyDevices);
}

TEST(PadLdd, TheInsertedBufferOwnsSlotsZeroAndOne) {
    // The audit that matters here. The reference memcpies all `len` slots out of
    // the inserted buffer and returns before the block that writes 0x0 into slot 0
    // and 0x7<<4|len/2 into slot 1 (cellPad.cpp:385 against :570-574). Regenerating
    // them instead would throw away the guest-side library's own header, which is
    // the one thing an LDD caller is in a position to get right and the model is
    // not: the whole point of the LDD path is that the library above it formats the
    // whole buffer itself.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    const u32 handle = pad.ldd_register_controller();

    std::array<u16, kPadMaxCodes> data{};
    // Deliberately not what the normal path would write, so a regenerated header
    // cannot pass by coincidence.
    data[0] = 0xbeef;
    data[1] = 0xcafe;
    ASSERT_EQ(pad.ldd_data_insert(static_cast<s32>(handle), data), kErrorNone);

    EXPECT_EQ(pad.read_data(handle, 0), kLenChangeDefault);
    const auto& out = pad.out_data(handle);
    EXPECT_EQ(out[0], 0xbeefu);
    EXPECT_EQ(out[1], 0xcafeu);
}

TEST(PadLdd, TheHeaderIsRegeneratedForAnOrdinaryPort) {
    // The other half of the same distinction, so the LDD exemption cannot be
    // mistaken for "the header is never written". A normal pad's slot 1 is the
    // model's own metadata: 0x7 in bits 7-4 and the length in halves.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_TRUE(pad.attach(0, 0x123));
    pad.press_button(0, Digital2Button::Cross, true);

    EXPECT_EQ(pad.read_data(0, 0), kLenChangeDefault);
    const auto& out = pad.out_data(0);
    EXPECT_EQ(out[0], 0u);
    EXPECT_EQ(out[1], (0x7u << 4) | (kLenChangeDefault / 2));
}

TEST(PadLdd, ReadIsServedFromTheInsertedData) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    const u32 handle = pad.ldd_register_controller();

    std::array<u16, kPadMaxCodes> data{};
    data[kOffsetDigital1] = 0x00ff;
    data[kOffsetDigital2] = 0x00f0;
    ASSERT_EQ(pad.ldd_data_insert(static_cast<s32>(handle), data), kErrorNone);

    EXPECT_EQ(pad.read_data(handle, 0), kLenChangeDefault);
    EXPECT_EQ(pad.out_data(handle)[kOffsetDigital1], 0x00ff);
    EXPECT_EQ(pad.out_data(handle)[kOffsetDigital2], 0x00f0);
}

TEST(PadLdd, ReadReportsEveryCallWithNoChangeWindow) {
    // The LDD branch returns before the change detection and the resend window,
    // so it reports on every call regardless.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    const u32 handle = pad.ldd_register_controller();
    std::array<u16, kPadMaxCodes> data{};
    ASSERT_EQ(pad.ldd_data_insert(static_cast<s32>(handle), data), kErrorNone);
    EXPECT_EQ(pad.read_data(handle, 0), kLenChangeDefault);
    EXPECT_EQ(pad.read_data(handle, 1), kLenChangeDefault);
    EXPECT_EQ(pad.read_data(handle, 100000), kLenChangeDefault);
}

TEST(PadLdd, GetPortNoOnANonLddPortIsFatal) {
    // Inconsistent with its siblings, which answer NO_DEVICE. Pinned so the
    // difference is deliberate rather than an accident.
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    ASSERT_EQ(pad.ldd_get_port_no(0), kErrorFatal);
    EXPECT_EQ(pad.ldd_data_insert(0, std::array<u16, kPadMaxCodes>{}), kErrorNoDevice);
}

TEST(PadLdd, HandlesAreRangeCheckedBeforeTheLddTest) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    EXPECT_EQ(pad.ldd_get_port_no(-1), kErrorInvalidParameter);
    EXPECT_EQ(pad.ldd_data_insert(kCellMaxPads, std::array<u16, kPadMaxCodes>{}),
              kErrorInvalidParameter);
    EXPECT_EQ(pad.ldd_get_port_no(kCellMaxPads), kErrorInvalidParameter);
}

TEST(PadLdd, UnregisterLeavesThePortDisconnected) {
    PadSystem pad;
    ASSERT_EQ(pad.init(2), kErrorNone);
    const u32 handle = pad.ldd_register_controller();
    ASSERT_EQ(pad.ldd_unregister_controller(static_cast<s32>(handle)), kErrorNone);
    EXPECT_EQ(pad.check_port(handle), kErrorNoDevice);

    // A second unregister sees a valid port that is no longer an LDD controller.
    // cellPadLddUnregisterController answers NO_DEVICE there (cellPad.cpp:1282-1283),
    // while cellPadLddGetPortNo answers FATAL for the identical situation
    // (cellPad.cpp:1258-1259). That upstream inconsistency is reproduced, not
    // smoothed over.
    EXPECT_EQ(pad.ldd_unregister_controller(static_cast<s32>(handle)), kErrorNoDevice);
    EXPECT_EQ(pad.ldd_get_port_no(static_cast<s32>(handle)), kErrorFatal);
}

TEST(PadLdd, UninitializedBeatsTheLddChecks) {
    PadSystem pad;
    EXPECT_EQ(pad.ldd_register_controller(), kErrorUninitialized);
    EXPECT_EQ(pad.ldd_get_port_no(0), kErrorUninitialized);
    EXPECT_EQ(pad.ldd_data_insert(0, std::array<u16, kPadMaxCodes>{}), kErrorUninitialized);
}

} // namespace
} // namespace cellforge::pad
