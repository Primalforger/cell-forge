#pragma once

#include <array>
#include <cstdint>

#include "../pad/pad.h"
#include "input.h"

// ---------------------------------------------------------------------------
// The top of the roadmap's input chain: turns one HostController into one port
// of the pad model.
//
// The direction matters. This only ever *writes* host input into the pad model
// and reads actuators back out; it never touches the reported buffers, the
// press/sensor modes or the resend window, which stay the pad model's business.
// A bridge that reached around those would be reimplementing the firmware.
//
// The read side is deliberately not here. `cellPadGetData` consults the sensor
// clock, so whoever serves that call owns the clock and calls
// PadSystem::read_data; a bridge has no reason to know the time.
// ---------------------------------------------------------------------------

namespace cellforge::input {

class PadBridge {
public:
    PadBridge(pad::PadSystem& pads, u32 port);

    // Reads the controller and applies it to the port. The first successful poll
    // attaches; a failed one detaches and silences the rumble. Returns whether
    // the controller is connected afterwards.
    bool poll(HostController& controller);

    // Pushes the port's actuators out, but only when they have changed since the
    // last push, and only for a device that has actuators.
    void sync_actuators(HostController& controller);

    bool connected() const { return connected_; }
    u32 port() const { return port_; }
    // Whether this poll's state differed from the last one. Lets a caller skip
    // work for a still pad without second-guessing the pad model's own change
    // detection, which is about the *buffer*, not about the device.
    bool changed() const { return changed_; }

private:
    void apply(const HostState& state, const ControllerMapping& mapping);
    void drop(HostController& controller);

    pad::PadSystem& pads_;
    u32 port_;
    bool connected_ = false;
    bool changed_ = false;
    bool have_previous_ = false;
    HostState previous_{};
    std::array<std::uint8_t, pad::kPadActuatorMax> last_rumble_{};
};

} // namespace cellforge::input
