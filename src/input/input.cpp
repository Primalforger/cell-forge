#include "input.h"

namespace cellforge::input {

u32 capability_mask(const ControllerMapping& mapping, bool has_actuators) {
    u32 mask = pad::kCapabilityPs3Conformity;

    // Analog sticks and triggers both land in the press slots as a pressure
    // value, which is the whole point of press mode, so either one enables it.
    if (!mapping.sticks.empty() || !mapping.triggers.empty()) {
        mask |= pad::kCapabilityPressMode;
    }
    if (!mapping.motion.empty()) {
        mask |= pad::kCapabilitySensorMode;
    }
    if (has_actuators) {
        mask |= pad::kCapabilityActuator;
    }

    return mask;
}

ControllerMapping default_dualshock_mapping() {
    ControllerMapping mapping;

    const auto d1 = [&mapping](HostButton button, pad::Digital1Button target) {
        mapping.digital1.push_back(Digital1Binding{static_cast<u32>(button), target});
    };
    const auto d2 = [&mapping](HostButton button, pad::Digital2Button target) {
        mapping.digital2.push_back(Digital2Binding{static_cast<u32>(button), target});
    };

    d2(HostButton::A, pad::Digital2Button::Cross);
    d2(HostButton::B, pad::Digital2Button::Circle);
    d2(HostButton::X, pad::Digital2Button::Square);
    d2(HostButton::Y, pad::Digital2Button::Triangle);

    d1(HostButton::Back, pad::Digital1Button::Select);
    d1(HostButton::Guide, pad::Digital1Button::Ps);
    d1(HostButton::Start, pad::Digital1Button::Start);
    d1(HostButton::LeftStick, pad::Digital1Button::L3);
    d1(HostButton::RightStick, pad::Digital1Button::R3);

    d1(HostButton::DpadUp, pad::Digital1Button::Up);
    d1(HostButton::DpadDown, pad::Digital1Button::Down);
    d1(HostButton::DpadLeft, pad::Digital1Button::Left);
    d1(HostButton::DpadRight, pad::Digital1Button::Right);

    // L1 and R1 are the shoulder buttons *near* the sticks, and they are plain
    // buttons. L2 and R2 are the wide lower triggers, and they are the ones with
    // analog pressure. Both the reference's evdev and SDL handlers separate them
    // this way (evdev: BTN_TL/BTN_TR versus ABS_Z/ABS_RZ), which is the opposite
    // of routing the trigger axes at L1/R1 -- a mix-up that would put the
    // analog value in a press slot that has none, and leave the real triggers
    // silent.
    d2(HostButton::LeftShoulder, pad::Digital2Button::L1);
    d2(HostButton::RightShoulder, pad::Digital2Button::R1);

    // A trigger binding reports the bit *and* puts the analog value in the
    // matching press slot, which a digital binding cannot do.
    mapping.triggers.push_back(TriggerBinding{static_cast<u32>(HostAxis::TriggerLeft),
                                              pad::Digital2Button::L2, 0});
    mapping.triggers.push_back(TriggerBinding{static_cast<u32>(HostAxis::TriggerRight),
                                              pad::Digital2Button::R2, 0});

    mapping.sticks.push_back(StickBinding{static_cast<u32>(HostAxis::LeftX),
                                          static_cast<u32>(HostAxis::LeftY), pad::Stick::LeftX,
                                          pad::Stick::LeftY});
    mapping.sticks.push_back(StickBinding{static_cast<u32>(HostAxis::RightX),
                                          static_cast<u32>(HostAxis::RightY), pad::Stick::RightX,
                                          pad::Stick::RightY});

    mapping.motion.push_back(MotionBinding{static_cast<u32>(HostAxis::AccelX), pad::Sensor::X,
                                           MotionKind::Accel});
    mapping.motion.push_back(MotionBinding{static_cast<u32>(HostAxis::AccelY), pad::Sensor::Y,
                                           MotionKind::Accel});
    mapping.motion.push_back(MotionBinding{static_cast<u32>(HostAxis::AccelZ), pad::Sensor::Z,
                                           MotionKind::Accel});
    mapping.motion.push_back(MotionBinding{static_cast<u32>(HostAxis::GyroY), pad::Sensor::G,
                                           MotionKind::Gyro});

    return mapping;
}

} // namespace cellforge::input
