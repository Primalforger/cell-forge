#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../pad/pad.h"
#include "input.h"

// ---------------------------------------------------------------------------
// The Host Controller layer for SDL3 (roadmap section 30, bottom of the chain).
//
// SDL3 rather than SDL2 because of one API: SDL2 has no gamepad sensor
// interface, so the accelerometer and gyro a PS3 pad can report would be
// unavailable. The reference made the same choice, in `sdl_pad_handler.cpp`.
//
// The split here is deliberate. Everything that turns an SDL device into host
// slots is in `translate`, which is a pure function over a `Device` snapshot and
// is tested without a controller attached. Everything that actually calls SDL is
// behind `DeviceSource`, so `Controller` and `InputSystem` are testable too.
// Only `SdlDeviceSource` needs real hardware to mean anything.
//
// Canonical slots are SDL's own ordinals for buttons and axes, so the
// translation is a copy rather than a shuffle. See input.h.
// ---------------------------------------------------------------------------

namespace cellforge::input::sdl {

// SDL_GAMEPAD_BUTTON_MAX and SDL_GAMEPAD_AXIS_MAX. Spelled out rather than
// included from SDL so that this header -- and everything downstream of it,
// including the tests -- does not need SDL's headers.
inline constexpr std::size_t kSdlButtonCount = 21;
inline constexpr std::size_t kSdlAxisCount = 6;

// SDL_JOYSTICK_AXIS_MAX, and the travel every SDL axis is measured in. A stick
// axis is signed over [-32767, 32767]; a trigger axis is [0, 32767].
inline constexpr s32 kSdlAxisMax = 32767;

// SDL_STANDARD_GRAVITY, which is what SDL reports acceleration in and what the
// reference divides by (sdl_pad_handler.cpp:663).
inline constexpr f32 kStandardGravity = 9.80665f;

// The reference's SDL defaults (sdl_pad_handler.cpp:142-150).
inline constexpr u32 kDefaultStickDeadzone = 8000;
inline constexpr u32 kDefaultAntiDeadzonePercent = 13;
inline constexpr u32 kDefaultTriggerThreshold = 0;

// One sample of a device, in SDL's own units. A plain struct on purpose: it is
// the boundary between "what SDL says" and "what the emulator means", and
// everything past that boundary is testable.
struct Device {
    std::array<bool, kSdlButtonCount> buttons{};
    // Signed for the sticks, non-negative for the triggers. SDL reports both on
    // the same scale, and does not distinguish them here.
    std::array<s16, kSdlAxisCount> axes{};

    // Acceleration in m/s^2 and angular velocity in rad/s, which is what
    // SDL_GetGamepadSensorData hands back.
    bool has_accel = false;
    std::array<float, 3> accel{};
    bool has_gyro = false;
    std::array<float, 3> gyro{};
};

// One device, and the only part of this layer that needs SDL. Abstracted so that
// Controller and InputSystem can be exercised with a fake.
//
// A source is bound to one SDL device for its lifetime, which is what lets
// InputSystem decide which device goes on which port.
class DeviceSource {
public:
    virtual ~DeviceSource() = default;

    // Whether the device is present and usable. Checked before a read, because a
    // device that has gone should not be reported as having simply gone quiet.
    virtual bool available() const = 0;
    virtual std::string name() const = 0;
    virtual std::uint16_t vendor_id() const = 0;
    virtual std::uint16_t product_id() const = 0;
    virtual bool has_accel() const = 0;
    virtual bool has_gyro() const = 0;
    virtual bool has_rumble() const = 0;

    // Reads the current state. False once the device is gone.
    virtual bool read(Device& out) = 0;
    // Low frequency motor first, then high, both 0..255. False if refused.
    virtual bool rumble(std::uint8_t lowfreq, std::uint8_t highfreq) = 0;
};

// The PS3 layout on SDL's ordinals.
//
// Two things here are not a detail, and both come from the reference:
//
//   - the trigger axes go to L2 and R2, not L1 and R1, because L1/R1 are the
//     shoulder buttons beside the sticks and have no analog value
//     (evdev_joystick_handler.cpp: BTN_TL/BTN_TR versus ABS_Z/ABS_RZ);
//   - the stick deadzone is 8000 and the anti-deadzone is 13% of full travel,
//     against an axis that runs to 32767, so the deadzone is about a quarter of
//     travel rather than a small one (sdl_pad_handler.cpp:142-146).
ControllerMapping sdl_mapping();

// Turns a device snapshot into host slots, given a mapping. Pure.
//
// The sensor unit conversions belong here rather than in the mapping, because
// they are a property of SDL's API: it reports m/s^2 and rad/s, and the host
// slots are milli-g and milli-degrees-per-second. The accelerometer's sign flip
// is *not* done here -- that is SDL's frame disagreeing with a DS3's, and it
// belongs in the mapping as an inversion, which is what MotionBinding::inverted
// is for.
void translate(const Device& device, const ControllerMapping& mapping, HostState& out);

// One SDL gamepad, as an Input API controller.
class Controller : public HostController {
public:
    explicit Controller(std::unique_ptr<DeviceSource> source);

    const std::string& name() const override { return name_; }
    const ControllerMapping& mapping() const override { return mapping_; }
    bool has_actuators() const override;
    bool poll(HostState& out) override;
    void set_rumble(std::uint8_t small, std::uint8_t large) override;

    std::uint16_t vendor_id() const { return vendor_id_; }
    std::uint16_t product_id() const { return product_id_; }
    // Whether the last rumble request was accepted. SDL can refuse, and a caller
    // that cannot tell has no way to report it.
    bool last_rumble_delivered() const { return last_rumble_delivered_; }

private:
    std::unique_ptr<DeviceSource> source_;
    ControllerMapping mapping_;
    std::string name_;
    std::uint16_t vendor_id_ = 0;
    std::uint16_t product_id_ = 0;
    bool has_rumble_ = false;
    bool last_rumble_delivered_ = true;
};

// Opens gamepads onto pad ports and drops the ones that go away.
//
// Owns SDL's gamepad subsystem for its lifetime. The emulator has no frame loop
// yet, so nothing calls poll() on this yet; it is here so the layer is complete
// and so the port assignment is a decision made in one place.
class InputSystem {
public:
    using DeviceSourceFactory = std::function<std::unique_ptr<DeviceSource>(std::int64_t)>;

    explicit InputSystem(pad::PadSystem& pads, DeviceSourceFactory factory = {});
    ~InputSystem();

    InputSystem(const InputSystem&) = delete;
    InputSystem& operator=(const InputSystem&) = delete;

    // Drives every attached gamepad, then picks up any that appeared and drops
    // any that went away. Call once per frame from whatever ends up owning the
    // frame.
    void poll();
    // How many gamepads are currently on a port.
    u32 connected() const;

private:
    struct Entry;

    pad::PadSystem& pads_;
    DeviceSourceFactory factory_;
    std::vector<std::unique_ptr<Entry>> entries_;
    bool owns_subsystem_ = false;
};

// The real DeviceSource, bound to one SDL gamepad.
//
// Takes an SDL instance id (an Sint64, mirrored as std::int64_t here to keep SDL
// out of this header) rather than an index, because SDL renumbers its indices as
// devices come and go and an index is not a stable name for a device.
std::unique_ptr<DeviceSource> make_sdl_device_source(std::int64_t instance_id);

// How long a rumble request plays for. The reference uses min_output_interval +
// 100ms (sdl_pad_handler.cpp:855) and also refuses to update faster than every
// 20ms because some pads cannot take it; one long call covers both, since it plays
// for its duration and the bridge only asks when something changed.
inline constexpr std::uint32_t kRumbleDurationMs = 120;

} // namespace cellforge::input::sdl
