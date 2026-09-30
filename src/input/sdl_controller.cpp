#include "sdl_controller.h"

#include <algorithm>

namespace cellforge::input::sdl {

namespace {

// SDL's signed axis into the +/-255 a stick slot is expressed in. Truncates toward
// zero, as everything else in this chain does, so full travel lands on exactly 255
// and centre on 127 rather than 128.
s32 to_stick_units(s16 raw)
{
    const f32 scaled = static_cast<f32>(raw) * (255.0f / static_cast<f32>(kSdlAxisMax));
    return static_cast<s32>(scaled);
}

} // namespace

ControllerMapping sdl_mapping()
{
    ControllerMapping mapping;
    auto& d1 = mapping.digital1;
    auto& d2 = mapping.digital2;
    auto& sticks = mapping.sticks;
    auto& triggers = mapping.triggers;
    auto& motion = mapping.motion;
    d1.reserve(12);
    d2.reserve(4);
    sticks.reserve(2);
    triggers.reserve(2);
    motion.reserve(4);

    // The two digital words are not "face buttons and shoulders": the face buttons
    // share digital2 with L1, R1, L2 and R2, and digital1 holds the nine system
    // and dpad bits (pad.h, Digital1Button and Digital2Button). Putting a face
    // button in digital1 would land it in a word the guest never reads.
    const Digital1Binding digital1_bindings[] = {
        {static_cast<u32>(HostButton::Back), pad::Digital1Button::Select},
        {static_cast<u32>(HostButton::Start), pad::Digital1Button::Start},
        {static_cast<u32>(HostButton::Guide), pad::Digital1Button::Ps},
        {static_cast<u32>(HostButton::LeftStick), pad::Digital1Button::L3},
        {static_cast<u32>(HostButton::RightStick), pad::Digital1Button::R3},
        {static_cast<u32>(HostButton::DpadUp), pad::Digital1Button::Up},
        {static_cast<u32>(HostButton::DpadDown), pad::Digital1Button::Down},
        {static_cast<u32>(HostButton::DpadLeft), pad::Digital1Button::Left},
        {static_cast<u32>(HostButton::DpadRight), pad::Digital1Button::Right},
    };
    for (const auto& b : digital1_bindings)
        d1.push_back(b);

    // Cross on the bottom, matching SDL_GameController's standard mapping and the
    // reference's South/East/West/North assignments (sdl_pad_handler.cpp:124-127).
    //
    // The two shoulders are buttons. They have no analog value, so they are
    // digital, and putting the trigger axes here instead would report a pressure
    // a DS3's L1 and R1 cannot produce.
    const Digital2Binding digital2_bindings[] = {
        {static_cast<u32>(HostButton::A), pad::Digital2Button::Cross},
        {static_cast<u32>(HostButton::B), pad::Digital2Button::Circle},
        {static_cast<u32>(HostButton::X), pad::Digital2Button::Square},
        {static_cast<u32>(HostButton::Y), pad::Digital2Button::Triangle},
        {static_cast<u32>(HostButton::LeftShoulder), pad::Digital2Button::L1},
        {static_cast<u32>(HostButton::RightShoulder), pad::Digital2Button::R1},
    };
    for (const auto& b : digital2_bindings)
        d2.push_back(b);

    // L2 and R2 are the wide lower triggers, and they are the analog ones.
    const u32 anti_deadzone = static_cast<u32>(
        0.01f * kDefaultAntiDeadzonePercent * static_cast<f32>(kSdlAxisMax));
    sticks.push_back(StickBinding{static_cast<u32>(HostAxis::LeftX),
                                  static_cast<u32>(HostAxis::LeftY),
                                  pad::Stick::LeftX,
                                  pad::Stick::LeftY,
                                  kDefaultStickDeadzone,
                                  anti_deadzone,
                                  static_cast<u32>(kSdlAxisMax),
                                  0,
                                  true});
    sticks.push_back(StickBinding{static_cast<u32>(HostAxis::RightX),
                                  static_cast<u32>(HostAxis::RightY),
                                  pad::Stick::RightX,
                                  pad::Stick::RightY,
                                  kDefaultStickDeadzone,
                                  anti_deadzone,
                                  static_cast<u32>(kSdlAxisMax),
                                  0,
                                  true});
    triggers.push_back(TriggerBinding{static_cast<u32>(HostAxis::TriggerLeft),
                                      pad::Digital2Button::L2,
                                      kDefaultTriggerThreshold,
                                      0,
                                      static_cast<u32>(kSdlAxisMax),
                                      false});
    triggers.push_back(TriggerBinding{static_cast<u32>(HostAxis::TriggerRight),
                                      pad::Digital2Button::R2,
                                      kDefaultTriggerThreshold,
                                      0,
                                      static_cast<u32>(kSdlAxisMax),
                                      false});

    // The accelerometer's three axes, inverted. SDL reports the device's own
    // frame and the reference negates all three getting to the DS3's
    // (sdl_pad_handler.cpp:665-667), so the sign belongs to the mapping and not
    // to the translation. The gyro is not inverted: the reference scales yaw as
    // it stands (:684), because the DS3 already reads its rotation that way round.
    motion.push_back(MotionBinding{static_cast<u32>(HostAxis::AccelX), pad::Sensor::X,
                                   MotionKind::Accel, true});
    motion.push_back(MotionBinding{static_cast<u32>(HostAxis::AccelY), pad::Sensor::Y,
                                   MotionKind::Accel, true});
    motion.push_back(MotionBinding{static_cast<u32>(HostAxis::AccelZ), pad::Sensor::Z,
                                   MotionKind::Accel, true});
    motion.push_back(MotionBinding{static_cast<u32>(HostAxis::GyroY), pad::Sensor::G,
                                   MotionKind::Gyro, false});

    return mapping;
}

void translate(const Device& device, const ControllerMapping& mapping, HostState& out)
{
    out = HostState{};

    for (const auto& b : mapping.digital1)
    {
        if (b.host_button < kHostMaxButtons)
            out.buttons[b.host_button] = b.host_button < kSdlButtonCount &&
                                         device.buttons[b.host_button];
    }
    for (const auto& b : mapping.digital2)
    {
        if (b.host_button < kHostMaxButtons)
            out.buttons[b.host_button] = b.host_button < kSdlButtonCount &&
                                         device.buttons[b.host_button];
    }

    for (const auto& s : mapping.sticks)
    {
        // Rescaled into the +/-255 space the deadzone expects, and this is the one
        // place it has to happen. NormalizeStickDeadzone divides by 255 to get a
        // magnitude, but `convert_axis` does not clamp what comes out, so handing it
        // a raw SDL count pins the stick at several times full deflection instead of
        // in range. The reference avoids this by normalizing each stick direction
        // through NormalizeStickInput first, which is ScaledInput over 0..thumb_max
        // and lands in 0..255, and only then differencing the two directions
        // (PadHandler.cpp:458 and :773). Full travel has to stay reachable, so the
        // scale is against SDL's maximum rather than a fudge.
        if (s.x_host_axis < kHostMaxAxes && s.x_host_axis < kSdlAxisCount)
            out.axes[s.x_host_axis] = to_stick_units(device.axes[s.x_host_axis]);
        if (s.y_host_axis < kHostMaxAxes && s.y_host_axis < kSdlAxisCount)
            out.axes[s.y_host_axis] = to_stick_units(device.axes[s.y_host_axis]);
    }

    for (const auto& t : mapping.triggers)
    {
        if (t.host_axis >= kHostMaxAxes || t.host_axis >= kSdlAxisCount)
            continue;
        // SDL's trigger axes are 0..32767, but a pad can report a small negative
        // on a trigger at rest, and the reference clamps that to zero rather than
        // letting it wrap (sdl_pad_handler.cpp:1013).
        out.axes[t.host_axis] = std::max<s16>(0, device.axes[t.host_axis]);
    }

    for (const auto& m : mapping.motion)
    {
        if (m.host_axis >= kHostMaxAxes)
            continue;
        if (m.kind == MotionKind::Accel)
        {
            if (!device.has_accel)
                continue;
            const std::size_t i = static_cast<std::size_t>(m.host_axis) -
                                  static_cast<std::size_t>(HostAxis::AccelX);
            out.axes[m.host_axis] = static_cast<s32>(device.accel[i] / kStandardGravity *
                                                     kMotionUnitScale);
        }
        else
        {
            if (!device.has_gyro)
                continue;
            const std::size_t i = static_cast<std::size_t>(m.host_axis) -
                                  static_cast<std::size_t>(HostAxis::GyroY);
            const f32 rad_s = device.gyro[i];
            out.axes[m.host_axis] =
                static_cast<s32>(rad_s * (180.0f / 3.14159265358979323846f) * kMotionUnitScale);
        }
    }
}

Controller::Controller(std::unique_ptr<DeviceSource> source)
    : source_(std::move(source)), mapping_(sdl_mapping())
{
    name_ = source_ ? source_->name() : std::string{};
    if (source_)
    {
        vendor_id_ = source_->vendor_id();
        product_id_ = source_->product_id();
        has_rumble_ = source_->has_rumble();
    }
}

bool Controller::has_actuators() const
{
    return has_rumble_;
}

bool Controller::poll(HostState& out)
{
    if (!source_ || !source_->available())
        return false;
    Device device;
    if (!source_->read(device))
        return false;
    translate(device, mapping_, out);
    return true;
}

void Controller::set_rumble(std::uint8_t small, std::uint8_t large)
{
    // A device that cannot rumble is not a failure, and asking anyway would make
    // every pad with no motors look broken.
    if (!source_ || !source_->available() || !has_rumble_)
        return;
    last_rumble_delivered_ = source_->rumble(small, large);
}

} // namespace cellforge::input::sdl
