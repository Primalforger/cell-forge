#include <gtest/gtest.h>

#include <cmath>

#include "../../src/input/bridge.h"
#include "../../src/input/sdl_controller.h"

namespace {

using namespace cellforge;
using namespace cellforge::input;
// The backend types live in the sdl namespace; only the mapping, the bridge and
// the slot layout are generic.
using sdl::Controller;
using sdl::DeviceSource;

// M_PI is not standard C++, and MSVC leaves it undefined.
constexpr double kPi = 3.14159265358979323846;

// A device this test drives by hand, so the whole backend can be exercised with
// no controller attached and no SDL. That is the point of keeping DeviceSource
// abstract: everything except the six lines that call SDL lives behind this.
class FakeSource final : public sdl::DeviceSource {
public:
    bool available() const override { return present; }
    std::string name() const override { return name_; }
    std::uint16_t vendor_id() const override { return 0x054c; }
    std::uint16_t product_id() const override { return 0x0268; }
    bool has_accel() const override { return accel_capable; }
    bool has_gyro() const override { return gyro_capable; }
    bool has_rumble() const override { return rumble_capable; }

    bool read(sdl::Device& out) override
    {
        if (!present)
            return false;
        out = device;
        return true;
    }

    bool rumble(std::uint8_t lowfreq, std::uint8_t highfreq) override
    {
        ++rumble_calls;
        last_low = lowfreq;
        last_high = highfreq;
        return accepts_rumble;
    }

    void press(u32 slot) { device.buttons[slot] = true; }
    void release(u32 slot) { device.buttons[slot] = false; }
    void set_axis(u32 slot, s16 value) { device.axes[slot] = value; }

    std::string name_ = "Test Pad";
    bool present = true;
    bool accel_capable = false;
    bool gyro_capable = false;
    bool rumble_capable = true;
    bool accepts_rumble = true;
    int rumble_calls = 0;
    std::uint8_t last_low = 0;
    std::uint8_t last_high = 0;
    sdl::Device device;
};

// Most of the tests below go through the bridge and look at pad data rather than
// at the mapping, because the pad data is what a game actually reads.
//
// Two things are needed to get there, and both are the pad model's own rules
// rather than anything about SDL. The port has to be initialized before a pad can
// be attached, and `out_data` only holds a real report after `read_data` -- a
// bridge writes *host input*, and the reported buffer is what a read produces from
// it.
struct Fixture : ::testing::Test {
    void SetUp() override
    {
        ASSERT_EQ(pads.init(4), pad::kErrorNone);
        auto owned = std::make_unique<FakeSource>();
        source = owned.get();
        controller = std::make_unique<sdl::Controller>(std::move(owned));
        bridge = std::make_unique<PadBridge>(pads, 0);
        bridge->poll(*controller);
    }

    // Serves the guest's read, which is what fills the reported buffer.
    void read() { pads.read_data(0, now_ms); }

    // A short read stops at eight slots, short of both the press slots (16..19) and
    // the sensor slots (20..23). A guest asks for the modes it wants before it
    // reads, so a test that wants those slots has to as well.
    void enable_press() { pads.set_port_setting(0, pad::kSettingPressOn); }
    void enable_sensors() { pads.set_port_setting(0, pad::kSettingSensorOn); }

    pad::PadSystem pads;
    std::unique_ptr<sdl::Controller> controller;
    std::unique_ptr<PadBridge> bridge;
    // Borrowed. The controller owns its source, so this is how a test reaches in to
    // move it without a second owner.
    FakeSource* source = nullptr;
    pad::u64 now_ms = 0;
};

} // namespace

// ---------------------------------------------------------------------------
// The mapping
// ---------------------------------------------------------------------------

TEST(SdlMapping, TheTriggerAxesAreL2AndR2AndNotTheShoulders)
{
    // The bug this pins: a DualShock 3's L1 and R1 are the shoulder buttons beside
    // the sticks and are plain buttons, while L2 and R2 are the wide lower
    // triggers and are the analog ones. The reference separates them that way in
    // both backends (evdev: BTN_TL/BTN_TR versus ABS_Z/ABS_RZ). Sending the
    // trigger axes at L1/R1 instead would report pressure a real L1 cannot produce
    // and leave the actual triggers silent.
    const ControllerMapping mapping = sdl::sdl_mapping();

    // The shoulders are in digital2 and L2/R2 are *not*, which is the whole point:
    // a digital binding cannot carry the analog pressure a trigger produces.
    int l1 = 0;
    int r1 = 0;
    int l2 = 0;
    int r2 = 0;
    for (const auto& b : mapping.digital2)
    {
        l1 += b.button == pad::Digital2Button::L1 ? 1 : 0;
        r1 += b.button == pad::Digital2Button::R1 ? 1 : 0;
        l2 += b.button == pad::Digital2Button::L2 ? 1 : 0;
        r2 += b.button == pad::Digital2Button::R2 ? 1 : 0;
    }
    EXPECT_EQ(l1, 1);
    EXPECT_EQ(r1, 1);
    EXPECT_EQ(l2, 0);
    EXPECT_EQ(r2, 0);

    // And the triggers themselves are bound to L2 and R2, at full travel.
    ASSERT_EQ(mapping.triggers.size(), 2u);
    EXPECT_EQ(mapping.triggers[0].button, pad::Digital2Button::L2);
    EXPECT_EQ(mapping.triggers[0].host_axis, static_cast<u32>(HostAxis::TriggerLeft));
    EXPECT_EQ(mapping.triggers[0].trigger_max, static_cast<u32>(sdl::kSdlAxisMax));
    EXPECT_EQ(mapping.triggers[1].button, pad::Digital2Button::R2);
    EXPECT_EQ(mapping.triggers[1].host_axis, static_cast<u32>(HostAxis::TriggerRight));
}

TEST(SdlMapping, TheShouldersAreDigitalAndSoCarryNoPressure)
{
    // L1 and R1 on a DS3 are buttons, so a digital binding is the honest one: it
    // reports a bit and no analog value. digital2 also holds the four face buttons,
    // which is why this is six entries and not two.
    const ControllerMapping mapping = sdl::sdl_mapping();
    ASSERT_EQ(mapping.digital2.size(), 6u);

    const Digital2Binding* left = nullptr;
    const Digital2Binding* right = nullptr;
    for (const auto& b : mapping.digital2)
    {
        if (b.button == pad::Digital2Button::L1)
            left = &b;
        if (b.button == pad::Digital2Button::R1)
            right = &b;
    }
    ASSERT_NE(left, nullptr);
    ASSERT_NE(right, nullptr);
    EXPECT_EQ(left->host_button, static_cast<u32>(HostButton::LeftShoulder));
    EXPECT_EQ(right->host_button, static_cast<u32>(HostButton::RightShoulder));
}

TEST(SdlMapping, TheDeadzoneIsTheReferencesQuarterOfTravel)
{
    // 8000 against an axis that runs to 32767, so the deadzone is about a quarter
    // of travel rather than a small one (sdl_pad_handler.cpp:144-145).
    const ControllerMapping mapping = sdl::sdl_mapping();
    ASSERT_EQ(mapping.sticks.size(), 2u);
    for (const auto& stick : mapping.sticks)
    {
        EXPECT_EQ(stick.deadzone, sdl::kDefaultStickDeadzone);
        EXPECT_EQ(stick.thumb_max, static_cast<u32>(sdl::kSdlAxisMax));
    }
}

TEST(SdlMapping, TheAntiDeadzoneIsThirteenPercent)
{
    const ControllerMapping mapping = sdl::sdl_mapping();
    ASSERT_EQ(mapping.sticks.size(), 2u);
    const u32 expected = static_cast<u32>(0.13f * static_cast<f32>(sdl::kSdlAxisMax));
    EXPECT_EQ(mapping.sticks[0].anti_deadzone, expected);
    EXPECT_EQ(mapping.sticks[1].anti_deadzone, expected);
}

TEST(SdlMapping, TheTriggersHaveNoThreshold)
{
    const ControllerMapping mapping = sdl::sdl_mapping();
    ASSERT_EQ(mapping.triggers.size(), 2u);
    EXPECT_EQ(mapping.triggers[0].threshold, 0u);
    EXPECT_EQ(mapping.triggers[1].threshold, 0u);
}

TEST(SdlMapping, TheAccelerometerIsInvertedAndTheGyroIsNot)
{
    // The reference negates all three accelerometer axes getting from SDL's frame
    // to a DS3's (sdl_pad_handler.cpp:665-667) but scales yaw as it stands
    // (:684), because a DS3 already reads its rotation that way round. Getting this
    // backwards on the gyro would make a player fight the camera.
    const ControllerMapping mapping = sdl::sdl_mapping();
    ASSERT_EQ(mapping.motion.size(), 4u);
    EXPECT_TRUE(mapping.motion[0].inverted);
    EXPECT_TRUE(mapping.motion[1].inverted);
    EXPECT_TRUE(mapping.motion[2].inverted);
    EXPECT_FALSE(mapping.motion[3].inverted);
    EXPECT_EQ(mapping.motion[3].kind, MotionKind::Gyro);
    EXPECT_EQ(mapping.motion[3].sensor, pad::Sensor::G);
}

TEST(SdlMapping, TheSticksInvertTheirYAxis)
{
    const ControllerMapping mapping = sdl::sdl_mapping();
    ASSERT_EQ(mapping.sticks.size(), 2u);
    for (const auto& stick : mapping.sticks)
        EXPECT_TRUE(stick.invert_y);
}

// ---------------------------------------------------------------------------
// The translation
// ---------------------------------------------------------------------------

TEST(SdlTranslate, AButtonLandsInItsOwnSlot)
{
    sdl::Device device;
    device.buttons[static_cast<u32>(HostButton::A)] = true;
    device.buttons[static_cast<u32>(HostButton::DpadLeft)] = true;

    HostState state;
    sdl::translate(device, sdl::sdl_mapping(), state);

    EXPECT_TRUE(state.buttons[static_cast<u32>(HostButton::A)]);
    EXPECT_TRUE(state.buttons[static_cast<u32>(HostButton::DpadLeft)]);
    EXPECT_FALSE(state.buttons[static_cast<u32>(HostButton::B)]);
}

TEST(SdlTranslate, AStickAxisKeepsItsSignAndIsRescaledToTheSlotsRange)
{
    // SDL reports a stick over [-32767, 32767] and a stick slot is +/-255, so the
    // value is scaled rather than copied -- but the sign is kept, and full travel
    // still lands exactly on the ends. There is no bias to subtract and no
    // 0..65535 range to halve: SDL's zero *is* centre, which is why no offset
    // appears here.
    sdl::Device device;
    device.axes[static_cast<u32>(HostAxis::LeftX)] = -20000;
    device.axes[static_cast<u32>(HostAxis::RightX)] = 20000;
    device.axes[static_cast<u32>(HostAxis::LeftY)] = sdl::kSdlAxisMax;
    device.axes[static_cast<u32>(HostAxis::RightY)] = -sdl::kSdlAxisMax;

    HostState state;
    sdl::translate(device, sdl::sdl_mapping(), state);

    EXPECT_LT(state.axes[static_cast<u32>(HostAxis::LeftX)], 0);
    EXPECT_GT(state.axes[static_cast<u32>(HostAxis::RightX)], 0);
    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::LeftX)],
              -state.axes[static_cast<u32>(HostAxis::RightX)]);
    // Full travel reaches the ends of the range exactly, not short of them.
    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::LeftY)], 255);
    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::RightY)], -255);
}

TEST(SdlTranslate, ATriggerRestsAtZeroAndClampsANegativeReading)
{
    // A trigger rests at 0 and travels up to 32767, which is already the Input
    // API's trigger convention, so it also copies across. The clamp is the
    // reference's (sdl_pad_handler.cpp:1013): a pad can report a small negative on
    // a trigger at rest, and letting that through would wrap it to a full pull.
    sdl::Device device;
    device.axes[static_cast<u32>(HostAxis::TriggerLeft)] = -50;
    device.axes[static_cast<u32>(HostAxis::TriggerRight)] = 0;

    HostState state;
    sdl::translate(device, sdl::sdl_mapping(), state);

    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::TriggerLeft)], 0);
    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::TriggerRight)], 0);
}

TEST(SdlTranslate, AccelerationBecomesMilliGAndIsNotFlippedHere)
{
    // One g in the +x direction is 1000 milli-g, and the sign survives the unit
    // change: flipping it is the mapping's inverted flag, because it is SDL's
    // frame disagreeing with a DS3's and not a change of scale.
    sdl::Device device;
    device.has_accel = true;
    device.accel[0] = sdl::kStandardGravity;

    HostState state;
    sdl::translate(device, sdl::sdl_mapping(), state);

    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::AccelX)], 1000);
}

TEST(SdlTranslate, GyroRadiansBecomeMilliDegreesPerSecond)
{
    // SDL reports rad/s and the host slot is milli-deg/s, so the arc in radians
    // has to become degrees first. Half a radian a second is 90 degrees a second,
    // and 90 degrees a second is 90000 milli-degrees a second.
    sdl::Device device;
    device.has_gyro = true;
    device.gyro[0] = static_cast<float>(kPi) / 2.0f;

    HostState state;
    sdl::translate(device, sdl::sdl_mapping(), state);

    EXPECT_NEAR(state.axes[static_cast<u32>(HostAxis::GyroY)], 90000, 2);
}

TEST(SdlTranslate, AbsentSensorsLeaveTheirSlotsAlone)
{
    // A controller with no gyro must not be sent a gyro of zero, because zero is
    // not the same as not having one: the bridge turns a live slot into a nonzero
    // sensor value and a dead one into a 512 resting value.
    sdl::Device device;
    device.has_accel = false;
    device.has_gyro = false;

    HostState state;
    sdl::translate(device, sdl::sdl_mapping(), state);

    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::AccelX)], 0);
    EXPECT_EQ(state.axes[static_cast<u32>(HostAxis::GyroY)], 0);
}

TEST(SdlTranslate, AnOutOfRangeSlotIsSkippedRatherThanWritten)
{
    // A mapping is data, and data can be wrong. A slot past the host arrays is
    // dropped instead of trusted, because writing it would be out of bounds.
    ControllerMapping mapping;
    mapping.digital1.push_back(Digital1Binding{9999, pad::Digital1Button::Select});
    mapping.sticks.push_back(StickBinding{8888, 7777});

    sdl::Device device;
    device.buttons[0] = true;
    HostState state;
    sdl::translate(device, mapping, state);
    SUCCEED();
}

TEST(SdlTranslate, EveryButtonTheMappingAsksForIsWithinTheDevice)
{
    // Guards the copy loops against a slot that has drifted past SDL's own arrays,
    // which would read out of bounds on a real device.
    const ControllerMapping mapping = sdl::sdl_mapping();
    for (const auto& b : mapping.digital1)
        EXPECT_LT(b.host_button, sdl::kSdlButtonCount);
    for (const auto& b : mapping.digital2)
        EXPECT_LT(b.host_button, sdl::kSdlButtonCount);
    for (const auto& t : mapping.triggers)
        EXPECT_LT(t.host_axis, sdl::kSdlAxisCount);
}

// ---------------------------------------------------------------------------
// The controller
// ---------------------------------------------------------------------------

TEST(SdlController, AGamepadWithRumbleReportsActuators)
{
    auto loud = std::make_unique<FakeSource>();
    loud->rumble_capable = true;
    sdl::Controller with_rumble(std::move(loud));

    auto quiet = std::make_unique<FakeSource>();
    quiet->rumble_capable = false;
    sdl::Controller without(std::move(quiet));

    // The pad model takes its actuator capability from here, so a pad with no
    // motors must not claim any or a game will wait for vibration forever.
    EXPECT_TRUE(with_rumble.has_actuators());
    EXPECT_FALSE(without.has_actuators());
}

TEST(SdlController, ADeviceThatIsNotThereFailsItsPoll)
{
    auto source = std::make_unique<FakeSource>();
    source->present = false;
    sdl::Controller gone(std::move(source));

    HostState state;
    EXPECT_FALSE(gone.poll(state));
}

TEST(SdlController, RumbleGoesOutAsTheLowFrequencyMotorFirst)
{
    // The reference's left motor is the low frequency one, and it sends that first
    // (sdl_pad_handler.cpp:862-863), so swapping the two arguments swaps which
    // motor buzzes.
    auto source = std::make_unique<FakeSource>();
    FakeSource& raw = *source;
    sdl::Controller controller(std::move(source));
    HostState state;
 controller.poll(state);

    controller.set_rumble(30, 200);
    EXPECT_EQ(raw.rumble_calls, 1);
    EXPECT_EQ(raw.last_low, 30u);
    EXPECT_EQ(raw.last_high, 200u);
    EXPECT_TRUE(controller.last_rumble_delivered());
}

TEST(SdlController, ADeviceWithNoMotorsIsNeverAskedToRumble)
{
    auto source = std::make_unique<FakeSource>();
    FakeSource& raw = *source;
    raw.rumble_capable = false;
    sdl::Controller controller(std::move(source));
    HostState state;
 controller.poll(state);

    controller.set_rumble(255, 255);
    EXPECT_EQ(raw.rumble_calls, 0);
}

TEST(SdlController, ARefusedRumbleIsReported)
{
    auto source = std::make_unique<FakeSource>();
    FakeSource& raw = *source;
    raw.accepts_rumble = false;
    sdl::Controller controller(std::move(source));
    HostState state;
 controller.poll(state);

    controller.set_rumble(10, 10);
    EXPECT_FALSE(controller.last_rumble_delivered());
}

// ---------------------------------------------------------------------------
// End to end, through the bridge into pad data
// ---------------------------------------------------------------------------

TEST_F(Fixture, AButtonPressReachesTheDigitalWord)
{
    source->press(static_cast<u32>(HostButton::A));
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    EXPECT_NE(data[pad::kOffsetDigital2] & static_cast<u16>(pad::Digital2Button::Cross), 0u);
    EXPECT_EQ(data[pad::kOffsetDigital2] & static_cast<u16>(pad::Digital2Button::Circle), 0u);
}

TEST_F(Fixture, TheShoulderButtonPressesL1AndCarriesNoPressure)
{
    enable_press();
    source->press(static_cast<u32>(HostButton::LeftShoulder));
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    EXPECT_NE(data[pad::kOffsetDigital2] & static_cast<u16>(pad::Digital2Button::L1), 0u);
    // A digital binding cannot report a pressure, and L1 has none.
    EXPECT_EQ(data[pad::kOffsetPressL1], 0u);
}

TEST_F(Fixture, APulledTriggerPressesL2AndCarriesItsPressure)
{
    enable_press();
    source->set_axis(static_cast<u32>(HostAxis::TriggerLeft), sdl::kSdlAxisMax);
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    EXPECT_NE(data[pad::kOffsetDigital2] & static_cast<u16>(pad::Digital2Button::L2), 0u);
    EXPECT_EQ(data[pad::kOffsetPressL2], 255u);
    // ... and the shoulders are untouched by it, which is the whole point of the
    // correction. A full left trigger is not a full left shoulder.
    EXPECT_EQ(data[pad::kOffsetPressL1], 0u);
}

TEST_F(Fixture, AStickAtRestStaysAtItsCentre)
{
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    // A converted centred axis reads 127, and the inverted Y comes back out as
    // 255 - 127 = 128. The two halves of the reference disagree about the centre by
    // one, which convert.h explains.
    EXPECT_EQ(data[pad::kOffsetAnalogLeftX], 127u);
    EXPECT_EQ(data[pad::kOffsetAnalogLeftY], 128u);
}

TEST_F(Fixture, AStickPushedRightMovesOnlyInX)
{
    source->set_axis(static_cast<u32>(HostAxis::LeftX), 30000);
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    EXPECT_GT(data[pad::kOffsetAnalogLeftX], 200u);
    EXPECT_NEAR(data[pad::kOffsetAnalogLeftY], 128u, 1u);
}

TEST_F(Fixture, AStickAtFullDeflectionReachesFullScale)
{
    // The one that catches a missing rescale. SDL reports a stick over +/-32767 and
    // the slot wants +/-255, and convert_axis does not clamp, so a raw count handed
    // straight through lands far past full deflection -- 2127 instead of 255, which a
    // game would read as a stick thrown past its stops.
    source->set_axis(static_cast<u32>(HostAxis::LeftX), sdl::kSdlAxisMax);
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    EXPECT_LE(data[pad::kOffsetAnalogLeftX], 255u);
    EXPECT_GT(data[pad::kOffsetAnalogLeftX], 250u);
}

TEST_F(Fixture, ASmallNudgeIsHeavilyAttenuatedByTheDeadzoneAndAntiDeadzone)
{
    // Inside the deadzone the stick is not ignored so much as held stiff, which is
    // what the 13% anti-deadzone is for. A real axis never reads exactly zero, so a
    // dead centre would leave the stick twitching with sensor noise; the
    // anti-deadzone trades a little travel near the middle for that. Pinned as
    // "heavily attenuated" rather than "zero", because zero would be a different
    // design.
    source->set_axis(static_cast<u32>(HostAxis::LeftX), 2000);
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    // A 6% deflection reports as a small move off centre, nowhere near full travel.
    EXPECT_GT(data[pad::kOffsetAnalogLeftX], 127u);
    EXPECT_LT(data[pad::kOffsetAnalogLeftX], 145u);
}

TEST_F(Fixture, ADeviceWithAnAccelerometerMovesItsSensorSlot)
{
    // Built with a live accelerometer so the reading has somewhere to go, since a
    // capability is settled when the controller is made.
    auto owned = std::make_unique<FakeSource>();
    owned->accel_capable = true;
    FakeSource* raw = owned.get();
    sdl::Controller sensed(std::move(owned));
    PadBridge sensor_bridge(pads, 0);
    sensor_bridge.poll(sensed);

    enable_sensors();
    raw->device.has_accel = true;
    raw->device.accel[0] = sdl::kStandardGravity; // +1g along the host's x
    sensor_bridge.poll(sensed);
    read();

    const auto& data = pads.out_data(0);
    // Inverted by the mapping, so this is 512 - 113 rather than 512 + 113.
    EXPECT_EQ(data[pad::kOffsetSensorX], 399u);
}

TEST_F(Fixture, AControllerWithNoSensorsLeavesTheSensorSlotsAtRest)
{
    enable_sensors();
    bridge->poll(*controller);
    read();

    const auto& data = pads.out_data(0);
    EXPECT_EQ(data[pad::kOffsetSensorX], 512u);
    EXPECT_EQ(data[pad::kOffsetSensorG], 512u);
}

TEST_F(Fixture, AnUnpluggedPadDetachesAndSilencesItsRumble)
{
    source->present = false;
    EXPECT_FALSE(bridge->poll(*controller));
    EXPECT_FALSE(bridge->connected());
}
