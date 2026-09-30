#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "bridge.h"
#include "input.h"

namespace cellforge::input {
namespace {

// A controller that reports whatever it is told to, so a test can move one thing
// and assert on exactly that.
class FakeController : public HostController {
public:
    FakeController() : mapping_(default_dualshock_mapping()) {}

    const std::string& name() const override { return name_; }
    const ControllerMapping& mapping() const override { return mapping_; }
    bool has_actuators() const override { return has_actuators_; }

    bool poll(HostState& out) override {
        if (!present_) {
            return false;
        }
        out = state_;
        return true;
    }

    void set_rumble(std::uint8_t small, std::uint8_t large) override {
        ++rumble_calls;
        rumble = {small, large};
    }

    ControllerMapping mapping_;
    bool present_ = true;
    bool has_actuators_ = true;
    HostState state_;
    std::array<std::uint8_t, 2> rumble{};
    int rumble_calls = 0;

private:
    std::string name_ = "fake";
};

struct Fixture {
    Fixture() {
        if (pads.init(4) != pad::kErrorNone) {
            ADD_FAILURE() << "init failed";
        }
        bridge = std::make_unique<PadBridge>(pads, 0);
    }

    // The first query after a change carries the sticky bit, the second does not.
    std::array<u32, pad::kPadMaxPortNum> status_after_polling() {
        u32 max_connect = 0;
        u32 now_connect = 0;
        u32 system_info = 0;
        std::array<u32, pad::kPadMaxPortNum> status{};
        std::array<u32, pad::kPadMaxPortNum> setting{};
        std::array<u32, pad::kPadMaxPortNum> capability{};
        std::array<u32, pad::kPadMaxPortNum> type{};
        if (pads.get_info2(max_connect, now_connect, system_info, status, setting, capability, type) !=
            pad::kErrorNone) {
            ADD_FAILURE() << "get_info2 failed";
        }
        return status;
    }

    u32 capability() {
        std::array<u32, pad::kPadMaxCapabilityInfo> info{};
        if (pads.get_capability_info(0, info) != pad::kErrorNone) {
            ADD_FAILURE() << "get_capability_info failed";
        }
        return info[0];
    }

    // Reads once so the out buffer is populated, and returns the reported length.
    // The default port setting is press-off and sensor-off, so a changed button
    // gives the short length.
    u32 read() { return pads.read_data(0, next_read_ms); }

    // The short length stops at eight slots, which is short of both the press
    // slots (16..19) and the sensor slots (20..23). A guest asks for the modes it
    // wants before it reads, so a test that wants to see those slots has to as
    // well, or it is reading a buffer that was never filled in.
    void enable_press() { pads.set_port_setting(0, pad::kSettingPressOn); }
    void enable_sensors() { pads.set_port_setting(0, pad::kSettingSensorOn); }

    pad::PadSystem pads;
    std::unique_ptr<PadBridge> bridge;
    pad::u64 next_read_ms = 0;
};

constexpr u16 kBit = static_cast<u16>(pad::Digital2Button::Cross);
constexpr std::size_t kCrossButton = static_cast<std::size_t>(HostButton::A);
constexpr std::size_t kLeftTrigger = static_cast<std::size_t>(HostAxis::TriggerLeft);

// ---------------------------------------------------------------------------
// Hotplug
// ---------------------------------------------------------------------------

TEST(InputBridge, TheFirstPollAttaches) {
    Fixture f;
    FakeController controller;

    EXPECT_FALSE(f.bridge->connected());
    EXPECT_TRUE(f.bridge->poll(controller));
    EXPECT_TRUE(f.bridge->connected());

    EXPECT_EQ(f.status_after_polling()[0], pad::kStatusConnected | pad::kStatusAssignChanges);
    // The bit is sticky, so it is gone on the next query.
    EXPECT_EQ(f.status_after_polling()[0], pad::kStatusConnected);
}

TEST(InputBridge, ADeviceGoingAwayDetachesThePort) {
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);
    f.status_after_polling();

    controller.present_ = false;
    EXPECT_FALSE(f.bridge->poll(controller));
    EXPECT_FALSE(f.bridge->connected());

    // Unplugging is a transition, so the sticky bit rides along with it.
    EXPECT_EQ(f.status_after_polling()[0], pad::kStatusDisconnected | pad::kStatusAssignChanges);
    EXPECT_EQ(f.status_after_polling()[0], pad::kStatusDisconnected);
}

TEST(InputBridge, AnAbsentDeviceDoesNotRaiseASecondAssignChanges) {
    // The sticky bit belongs to a connection *transition*, and a poll that
    // changes nothing is not one. Worth pinning because a bridge that attached
    // and detached every frame would make this flicker forever.
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);
    f.status_after_polling();

    controller.present_ = false;
    f.bridge->poll(controller);
    f.status_after_polling();

    controller.present_ = true;
    f.bridge->poll(controller);
    // This *is* a transition back, so the bit is expected here.
    EXPECT_EQ(f.status_after_polling()[0], pad::kStatusConnected | pad::kStatusAssignChanges);
}

// ---------------------------------------------------------------------------
// Capability
// ---------------------------------------------------------------------------

TEST(InputBridge, CapabilityFollowsTheMappingAndTheDevice) {
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);

    // The default mapping has sticks, triggers and motion, and the device has
    // rumble, so every capability the pad model knows about is set.
    EXPECT_EQ(f.capability(),
              pad::kCapabilityPs3Conformity | pad::kCapabilityPressMode | pad::kCapabilitySensorMode |
                  pad::kCapabilityActuator);
}

TEST(InputBridge, ADigitalOnlyPadClaimsNoneOfTheOptionalModes) {
    Fixture f;
    FakeController controller;
    controller.mapping_ = ControllerMapping{};
    controller.mapping_.digital1.push_back(
        Digital1Binding{static_cast<u32>(HostButton::Start), pad::Digital1Button::Start});
    controller.has_actuators_ = false;
    f.bridge->poll(controller);

    EXPECT_EQ(f.capability(), pad::kCapabilityPs3Conformity);
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------

TEST(InputBridge, AButtonPressReachesThePadModel) {
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);

    controller.state_.buttons[kCrossButton] = true;
    f.bridge->poll(controller);

    EXPECT_EQ(f.read(), pad::kLenChangeDefault);
    EXPECT_EQ(f.pads.out_data(0)[pad::kOffsetDigital2] & kBit, kBit);
}

TEST(InputBridge, ReleasingTheButtonReportsTheChangeBack) {
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);

    controller.state_.buttons[kCrossButton] = true;
    f.bridge->poll(controller);
    f.read();

    controller.state_.buttons[kCrossButton] = false;
    f.bridge->poll(controller);

    EXPECT_EQ(f.read(), pad::kLenChangeDefault);
    EXPECT_EQ(f.pads.out_data(0)[pad::kOffsetDigital2] & kBit, 0u);
}

TEST(InputBridge, ChangedTracksTheDeviceNotTheBuffer) {
    // The bridge answers "did the device move", which is a different question from
    // the pad model's "did the buffer change" -- a button pressed and released
    // between two reads moves the device twice and the buffer not at all.
    Fixture f;
    FakeController controller;

    f.bridge->poll(controller);
    EXPECT_TRUE(f.bridge->changed());

    f.bridge->poll(controller);
    EXPECT_FALSE(f.bridge->changed());

    controller.state_.buttons[kCrossButton] = true;
    f.bridge->poll(controller);
    EXPECT_TRUE(f.bridge->changed());
}

// ---------------------------------------------------------------------------
// Triggers
// ---------------------------------------------------------------------------

TEST(InputBridge, ATriggerReportsBothItsBitAndItsPressure) {
    // A digital binding can only give the bit. The pressure slot is the reason
    // triggers are a separate binding kind, and it is the reason the default
    // mapping routes the shoulders through one.
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);
    f.enable_press();

    controller.state_.axes[kLeftTrigger] = 255;
    f.bridge->poll(controller);
    EXPECT_EQ(f.read(), pad::kLenChangePressOn);

    const auto& data = f.pads.out_data(0);
    EXPECT_EQ(data[pad::kOffsetDigital2] & static_cast<u16>(pad::Digital2Button::L2),
              static_cast<u16>(pad::Digital2Button::L2));
    EXPECT_EQ(data[pad::kOffsetPressL2], 255u);
}

TEST(InputBridge, ATriggerSittingOnItsThresholdIsNotPressed) {
    Fixture f;
    FakeController controller;
    controller.mapping_ = default_dualshock_mapping();
    controller.mapping_.triggers[0].threshold = 30;
    f.bridge->poll(controller);
    f.enable_press();

    controller.state_.axes[kLeftTrigger] = 30;
    f.bridge->poll(controller);
    f.read();

    const auto& data = f.pads.out_data(0);
    EXPECT_EQ(data[pad::kOffsetDigital2] & static_cast<u16>(pad::Digital2Button::L2), 0u);
    EXPECT_EQ(data[pad::kOffsetPressL2], 0u);
}

TEST(InputBridge, AnInvertedTriggerIsFullyOnAtItsRestingEnd) {
    Fixture f;
    FakeController controller;
    controller.mapping_ = default_dualshock_mapping();
    controller.mapping_.triggers[0].inverted = true;
    f.bridge->poll(controller);
    f.enable_press();

    controller.state_.axes[kLeftTrigger] = 0;
    f.bridge->poll(controller);
    f.read();

    // Resting on an inverted trigger reads as a full pull, because the mapping is
    // the thing that says which end of the device's travel is "on".
    EXPECT_EQ(f.pads.out_data(0)[pad::kOffsetPressL2], 255u);
}

// ---------------------------------------------------------------------------
// Sticks
// ---------------------------------------------------------------------------

TEST(InputBridge, AStickReachesTheAnalogSlots) {
    // Stick host axes are centred on zero, unlike a trigger's. Full right is +255.
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);

    controller.state_.axes[static_cast<std::size_t>(HostAxis::LeftX)] = 255;
    f.bridge->poll(controller);
    f.read();

    const auto& data = f.pads.out_data(0);
    EXPECT_EQ(data[pad::kOffsetAnalogLeftX], 255u);
    // The Y axis converts to the centre, then the reference's `255 - y` inversion
    // turns that into the top of the range.
    EXPECT_EQ(data[pad::kOffsetAnalogLeftY], 128u);
}

TEST(InputBridge, StickInversionIsTheReferencesPostConversionSubtraction) {
    // `255 - convert_axis(0)` is 128, whereas negating the input before
    // conversion gives convert_axis(0) == 127. The two differ by one because
    // convert_axis truncates a half step and this subtracts an integer.
    Fixture f;
    FakeController controller;
    controller.mapping_ = default_dualshock_mapping();
    controller.mapping_.sticks[0].invert_y = false;
    f.bridge->poll(controller);
    f.read();

    EXPECT_EQ(f.pads.out_data(0)[pad::kOffsetAnalogLeftY], 127u);
}

// ---------------------------------------------------------------------------
// Motion
// ---------------------------------------------------------------------------

TEST(InputBridge, MotionReachesTheSensorSlots) {
    // Host axes are milli-units: 1000 is 1G, or 1 degree per second for the gyro.
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);
    f.enable_sensors();

    controller.state_.axes[static_cast<std::size_t>(HostAxis::AccelZ)] = 1000;
    controller.state_.axes[static_cast<std::size_t>(HostAxis::GyroY)] = 90000;
    f.bridge->poll(controller);
    EXPECT_EQ(f.read(), pad::kLenChangeSensorOn);

    const auto& data = f.pads.out_data(0);
    EXPECT_EQ(data[pad::kOffsetSensorZ], 625u);  // 512 + 113
    EXPECT_EQ(data[pad::kOffsetSensorG], 635u);  // 512 + 123
}

TEST(InputBridge, APadWithNoMotionMappingDoesNotClaimSensorMode) {
    Fixture f;
    FakeController controller;
    controller.mapping_ = default_dualshock_mapping();
    controller.mapping_.motion.clear();
    f.bridge->poll(controller);

    EXPECT_EQ(f.capability() & pad::kCapabilitySensorMode, 0u);
}

// ---------------------------------------------------------------------------
// Actuators
// ---------------------------------------------------------------------------

TEST(InputBridge, AnActuatorChangeReachesTheDeviceOnce) {
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);
    EXPECT_EQ(controller.rumble_calls, 0);

    ASSERT_EQ(f.pads.set_act_direct(0, {64, 128}), pad::kErrorNone);
    f.bridge->poll(controller);
    EXPECT_EQ(controller.rumble, (std::array<std::uint8_t, 2>{64, 128}));
    EXPECT_EQ(controller.rumble_calls, 1);

    // Unchanged motors are not re-sent, so a poll loop does not hammer the device.
    f.bridge->poll(controller);
    EXPECT_EQ(controller.rumble_calls, 1);

    ASSERT_EQ(f.pads.set_act_direct(0, {65, 128}), pad::kErrorNone);
    f.bridge->poll(controller);
    EXPECT_EQ(controller.rumble, (std::array<std::uint8_t, 2>{65, 128}));
    EXPECT_EQ(controller.rumble_calls, 2);
}

TEST(InputBridge, ADeviceWithNoActuatorsIsNeverAskedToRumble) {
    // The pad model refuses the request in the first place, because a device
    // that cannot rumble is not attached with the actuator capability. So there
    // is never a motor value for the bridge to push out.
    Fixture f;
    FakeController controller;
    controller.has_actuators_ = false;
    f.bridge->poll(controller);

    EXPECT_EQ(f.pads.set_act_direct(0, {200, 200}), pad::kErrorUnsupportedGamepad);
    f.bridge->poll(controller);
    EXPECT_EQ(controller.rumble_calls, 0);
}

TEST(InputBridge, UnpluggingSilencesTheRumbleFirst) {
    // A pad that was buzzing when it was unplugged should not keep buzzing.
    Fixture f;
    FakeController controller;
    f.bridge->poll(controller);
    ASSERT_EQ(f.pads.set_act_direct(0, {200, 0}), pad::kErrorNone);
    f.bridge->poll(controller);
    ASSERT_EQ(controller.rumble, (std::array<std::uint8_t, 2>{200, 0}));

    controller.present_ = false;
    f.bridge->poll(controller);
    EXPECT_EQ(controller.rumble, (std::array<std::uint8_t, 2>{0, 0}));
}

// ---------------------------------------------------------------------------
// Bad mappings
// ---------------------------------------------------------------------------

TEST(InputBridge, SlotsOutsideTheHostStateAreSkipped) {
    // A mapping comes from config, so it can be wrong. Skipping beats reading off
    // the end of the host state.
    Fixture f;
    FakeController controller;
    controller.mapping_ = ControllerMapping{};
    controller.mapping_.digital1.push_back(
        Digital1Binding{kHostMaxButtons + 5, pad::Digital1Button::Start});
    controller.mapping_.sticks.push_back(
        StickBinding{kHostMaxAxes + 1, kHostMaxAxes + 2, pad::Stick::RightX, pad::Stick::RightY});
    controller.mapping_.triggers.push_back(
        TriggerBinding{kHostMaxAxes + 3, pad::Digital2Button::R1, 0});
    controller.mapping_.motion.push_back(
        MotionBinding{kHostMaxAxes + 4, pad::Sensor::X, MotionKind::Accel});

    EXPECT_TRUE(f.bridge->poll(controller));
}

} // namespace
} // namespace cellforge::input
