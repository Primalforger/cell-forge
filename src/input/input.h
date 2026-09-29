#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "../pad/pad.h"
#include "convert.h"

// ---------------------------------------------------------------------------
// The Input API: the middle layer of the roadmap's three-layer input chain
// (PS3 Input -> Input API -> Host Controller).
//
// `src/pad` is the PS3 Input layer and knows nothing about hardware. This is
// what sits between it and a real controller, and it exists so that neither side
// has to know about the other: a backend fills in a HostState of raw slots, a
// ControllerMapping says what those slots mean, and a PadBridge turns one into
// the other through the pad model's own host-input entry points.
//
// Raw slots rather than normalized floats, deliberately. A device's counts, its
// travel and its resting point are all device-specific, and the reference keeps
// them per-device for exactly this reason -- evdev hands back keycodes and axis
// codes, and a config gives them meaning (evdev_joystick_handler.cpp:1522).
// A host that reported already-normalized floats would push its own deadzone
// into every backend, and the emulator's config could no longer correct it.
// ---------------------------------------------------------------------------

namespace cellforge::input {

// The canonical slot layout. Ordinals are the wire format between a backend and
// a mapping, so they are spelled out rather than left to the enum alone.
//
// This is SDL_GameController's ordering, chosen because it is the layout a
// backend is most likely to be filling in already.
enum class HostButton : u32 {
    A = 0,
    B,
    X,
    Y,
    Back,
    Guide,
    Start,
    LeftStick,
    RightStick,
    LeftShoulder,
    RightShoulder,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
};

enum class HostAxis : u32 {
    LeftX = 0,
    LeftY,
    RightX,
    RightY,
    TriggerLeft,
    TriggerRight,
    AccelX,
    AccelY,
    AccelZ,
    GyroY,
};

// Room for a full pad plus the three motion axes and the gyro. Out-of-range
// slot references in a mapping are skipped rather than trusted.
inline constexpr u32 kHostMaxButtons = 32;
inline constexpr u32 kHostMaxAxes = 16;

// One poll of a device, in its own units.
struct HostState {
    std::array<bool, kHostMaxButtons> buttons{};
    std::array<s32, kHostMaxAxes> axes{};
};

// A host button that is simply a bit. Both overloads exist because the pad
// model's two digital words reuse bit values, and a mapping is where a device's
// flat button list meets that.
struct Digital1Binding {
    u32 host_button = 0;
    pad::Digital1Button button = pad::Digital1Button::Select;
};

struct Digital2Binding {
    u32 host_button = 0;
    pad::Digital2Button button = pad::Digital2Button::L2;
};

// A stick is bound as a *pair*, because the deadzone is radial: normalizing each
// component on its own would gate a square. See convert.h.
//
// Note the unit convention, which is not the same as a trigger's. A stick host
// axis is *centred on zero* and travels either side of it, because
// NormalizeStickDeadzone divides by 255 and hands the result straight to
// convert_axis, which expects [-1, 1]. A trigger host axis is 0-based with
// release at 0. The reference makes the same split, feeding centered
// `stick_val[]` to convert_stick_values while triggers go through
// NormalizeTriggerInput (evdev_joystick_handler.cpp:1306-1320).
struct StickBinding {
    u32 x_host_axis = 0;
    u32 y_host_axis = 0;
    pad::Stick x_stick = pad::Stick::LeftX;
    pad::Stick y_stick = pad::Stick::LeftY;
    u32 deadzone = 0;
    u32 anti_deadzone = 0;
    u32 thumb_max = kThumbMax;
    u32 squircle_factor = 0;
    // Applied *after* conversion, as `255 - y` on the converted value, which is
    // how the reference does it for both sticks (evdev_joystick_handler.cpp:1317
    // and :1320). Not the same as negating the input, because the conversion
    // truncates and `255 - y` subtracts an already-truncated integer. On by
    // default, matching the reference.
    bool invert_y = true;
};

// A trigger is an analog axis that also reports a digital bit, and the bit
// carries the analog value as its pressure. `threshold` is in the device's own
// units, not a percentage.
struct TriggerBinding {
    u32 host_axis = 0;
    pad::Digital2Button button = pad::Digital2Button::L1;
    u32 threshold = 0;
    u32 trigger_min = kTriggerMin;
    u32 trigger_max = kTriggerMax;
    bool inverted = false; // axis is fully on at `trigger_min` rather than `trigger_max`
};

// Which physical quantity a motion axis carries. It decides the conversion, and
// it is not a guess: the reference scales the three accelerometer axes by 1G
// and the gyro by a different factor (PadHandler.cpp:935-941).
enum class MotionKind { Accel, Gyro };

// The host axis is in milli-units of the kind -- milli-g, or milli-degrees per
// second -- rather than raw device counts. Integer all the way down, and the
// conversion to the pad's 0..1023 slots is the reference's own relation, so a
// host that reports counts can divide them into milli-units itself and get the
// same result the reference would have produced.
struct MotionBinding {
    u32 host_axis = 0;
    pad::Sensor sensor = pad::Sensor::X;
    MotionKind kind = MotionKind::Accel;
    bool inverted = false; // negate the physical value before converting
};

struct ControllerMapping {
    std::vector<Digital1Binding> digital1;
    std::vector<Digital2Binding> digital2;
    std::vector<StickBinding> sticks;
    std::vector<TriggerBinding> triggers;
    std::vector<MotionBinding> motion;
};

// The capability mask to report to a guest for a controller using `mapping`.
//
// Grounded in the reference's own idea of what a device has
// (get_capabilities, PadHandler.cpp:220): analog sticks and triggers need press
// mode because the press slots carry analog pressure, motion needs sensor mode,
// and rumble is the actuator. A device with none of those still answers as a
// conforming pad, which is what a digital-only controller is.
u32 capability_mask(const ControllerMapping& mapping, bool has_actuators);

// A DualShock 3 on the canonical slots: sticks on the two pairs, shoulders as
// triggers so their pressure reaches the press slots, motion on the last four
// axes.
ControllerMapping default_dualshock_mapping();

// What the emulator asks of a controller. Backends -- evdev, XInput, a replay
// log, a test double -- implement this and nothing above them changes.
class HostController {
public:
    virtual ~HostController() = default;

    virtual const std::string& name() const = 0;
    virtual const ControllerMapping& mapping() const = 0;

    // Whether rumble can be delivered. The pad model reports the actuator
    // capability from this, and sync_actuators skips a device that cannot.
    virtual bool has_actuators() const = 0;

    // Fills `out` with the current state. False means the device went away, which
    // is how a bridge learns to detach.
    virtual bool poll(HostState& out) = 0;

    // Vibration, the roadmap's "where practical".
    virtual void set_rumble(std::uint8_t small, std::uint8_t large) = 0;
};

} // namespace cellforge::input
