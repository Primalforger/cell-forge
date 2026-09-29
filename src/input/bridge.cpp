#include "bridge.h"

namespace cellforge::input {

PadBridge::PadBridge(pad::PadSystem& pads, u32 port) : pads_(pads), port_(port) {}

bool PadBridge::poll(HostController& controller) {
    HostState state;
    if (!controller.poll(state)) {
        drop(controller);
        return false;
    }

    const ControllerMapping& mapping = controller.mapping();

    if (!connected_) {
        pads_.attach(port_, capability_mask(mapping, controller.has_actuators()));
        connected_ = true;
    }

    changed_ = !have_previous_ || state.buttons != previous_.buttons || state.axes != previous_.axes;
    previous_ = state;
    have_previous_ = true;

    apply(state, mapping);
    sync_actuators(controller);
    return true;
}

void PadBridge::drop(HostController& controller) {
    if (connected_) {
        // Stop the hardware before letting go of the port, so a pad that was
        // buzzing when it was unplugged does not keep buzzing.
        if (last_rumble_[0] || last_rumble_[1]) {
            controller.set_rumble(0, 0);
        }
        pads_.detach(port_);
        connected_ = false;
    }

    last_rumble_ = {};
    have_previous_ = false;
}

void PadBridge::sync_actuators(HostController& controller) {
    if (!connected_ || !controller.has_actuators()) {
        return;
    }

    const std::array<std::uint8_t, pad::kPadActuatorMax> motors = pads_.motor(port_);
    if (motors == last_rumble_) {
        return;
    }

    last_rumble_ = motors;
    controller.set_rumble(motors[0], motors[1]);
}

void PadBridge::apply(const HostState& state, const ControllerMapping& mapping) {
    for (const Digital1Binding& binding : mapping.digital1) {
        if (binding.host_button < kHostMaxButtons) {
            pads_.press_button(port_, binding.button, state.buttons[binding.host_button]);
        }
    }

    for (const Digital2Binding& binding : mapping.digital2) {
        if (binding.host_button < kHostMaxButtons) {
            pads_.press_button(port_, binding.button, state.buttons[binding.host_button]);
        }
    }

    for (const StickBinding& binding : mapping.sticks) {
        if (binding.x_host_axis >= kHostMaxAxes || binding.y_host_axis >= kHostMaxAxes) {
            continue;
        }

        auto [x, y_out] = normalize_stick_deadzone(state.axes[binding.x_host_axis],
                                                   state.axes[binding.y_host_axis],
                                                   binding.deadzone, binding.anti_deadzone,
                                                   binding.thumb_max);
        if (binding.squircle_factor) {
            convert_to_squircle_point(x, y_out, binding.squircle_factor);
        }
        if (binding.invert_y) {
            // `255 - y` on the converted value, which is what the reference does
            // and is not the same as negating the input: convert_axis truncates,
            // so this subtracts an integer while negating before would truncate
            // a differently-signed float.
            y_out = static_cast<std::uint16_t>(255u - y_out);
        }

        pads_.set_stick(port_, binding.x_stick, x);
        pads_.set_stick(port_, binding.y_stick, y_out);
    }

    // After the digital lists, so a trigger binding wins the bit if a device maps
    // the same button twice -- the analog value is the more useful of the two.
    for (const TriggerBinding& binding : mapping.triggers) {
        if (binding.host_axis >= kHostMaxAxes) {
            continue;
        }

        s32 raw = state.axes[binding.host_axis];
        if (binding.inverted) {
            const s32 lo = static_cast<s32>(binding.trigger_min);
            const s32 hi = static_cast<s32>(binding.trigger_max);
            if (raw >= lo && raw <= hi) {
                raw = lo + hi - raw;
            }
        }

        const bool pressed = raw > static_cast<s32>(binding.threshold);
        u16 value = 0;
        if (pressed) {
            const s32 clamped = raw < 0 ? 0 : (raw > 0xFFFF ? 0xFFFF : raw);
            value = normalize_trigger_input(static_cast<u16>(clamped), binding.threshold,
                                            binding.trigger_min, binding.trigger_max);
        }

        pads_.press_button(port_, binding.button, pressed, value);
    }

    for (const MotionBinding& binding : mapping.motion) {
        if (binding.host_axis >= kHostMaxAxes) {
            continue;
        }

        f32 units = static_cast<f32>(state.axes[binding.host_axis]) / kMotionUnitScale;
        if (binding.inverted) {
            units = -units;
        }

        const u16 value = binding.kind == MotionKind::Gyro ? gyro_deg_s_to_raw(units)
                                                          : accel_g_to_raw(units);
        pads_.set_sensor(port_, binding.sensor, value);
    }
}

} // namespace cellforge::input
