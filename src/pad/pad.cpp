#include "pad.h"

#include <algorithm>

namespace cellforge::pad {

namespace {

// The press slot each pressure-capable button drives, or 0 when it has none
// (cellPad.cpp:435-468). A dpad button is pressure-capable on word 1 and a
// face or shoulder button on word 2; Start, Select, PS and the stick clicks
// are not.
struct PressRoute {
    u32 code;
    u32 press_offset;
};

constexpr PressRoute kDigital1Press[] = {
    {0x00000001, 0}, // Select
    {0x00000002, 0}, // L3
    {0x00000004, 0}, // R3
    {0x00000008, 0}, // Start
    {0x00000010, kOffsetPressUp},
    {0x00000020, kOffsetPressRight},
    {0x00000040, kOffsetPressDown},
    {0x00000080, kOffsetPressLeft},
    {0x00000100, 0}, // Ps
};

constexpr PressRoute kDigital2Press[] = {
    {0x00000001, kOffsetPressL2}, {0x00000002, kOffsetPressR2}, {0x00000004, kOffsetPressL1},
    {0x00000008, kOffsetPressR1}, {0x00000010, kOffsetPressTriangle},
    {0x00000020, kOffsetPressCircle}, {0x00000040, kOffsetPressCross},
    {0x00000080, kOffsetPressSquare},
};

template <size_t N>
u32 press_offset_for(const PressRoute (&routes)[N], u32 code) {
    for (const PressRoute& route : routes) {
        if (route.code == code) {
            return route.press_offset;
        }
    }
    return 0;
}

constexpr u32 kStickOffset[] = {kOffsetAnalogLeftX, kOffsetAnalogLeftY, kOffsetAnalogRightX,
                                kOffsetAnalogRightY};

constexpr u32 kSensorOffset[] = {kOffsetSensorX, kOffsetSensorY, kOffsetSensorZ, kOffsetSensorG};

bool is_error(u32 value) {
    return value >= kErrorBase;
}

} // namespace

u32 PadSystem::max_connect_clamped() const {
    // pad_info::get_max_connect, cellPad.h:129-132.
    return std::min<u32>(max_connect_, kPadMaxPortNum);
}

const ReportedPort& PadSystem::reported(u32 port) const {
    static const ReportedPort kEmpty{};
    if (port >= kPadMaxPortNum) {
        return kEmpty;
    }
    return reported_[port];
}

u32 PadSystem::port_setting(u32 port) const {
    if (port >= kPadMaxPortNum) {
        return 0;
    }
    return port_setting_[port];
}

u32 PadSystem::init(u32 max_connect) {
    // cellPadInit, cellPad.cpp:257-289. The already-initialized test runs
    // first, so a bad max_connect does not turn a second init into an
    // INVALID_PARAMETER.
    if (max_connect_ != 0) {
        return kErrorAlreadyInitialized;
    }
    if (max_connect == 0 || max_connect > kCellMaxPads) {
        return kErrorInvalidParameter;
    }

    max_connect_ = max_connect;
    // fill(PRESS_OFF | SENSOR_OFF). Both off constants are spelled 0x0
    // upstream, so this resets to zero rather than to "some default".
    port_setting_.fill(kSettingPressOff | kSettingSensorOff);
    reported_.fill(ReportedPort{});

    // Note the reference does not touch the per-port buffers here, so a system
    // that is ended and re-initialised keeps whatever they last held. That is
    // reproduced by not resetting them.
    return kErrorNone;
}

u32 PadSystem::end() {
    // cellPadEnd, cellPad.cpp:291-304.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    max_connect_ = 0;
    return kErrorNone;
}

void PadSystem::reset_buffer(Port& port) {
    // clear_pad_buffer, cellPad.cpp:306-324: a cleared buffer is not all zeros.
    port.state.fill(0);
    port.state[kOffsetAnalogLeftX] = kAnalogCenter;
    port.state[kOffsetAnalogLeftY] = kAnalogCenter;
    port.state[kOffsetAnalogRightX] = kAnalogCenter;
    port.state[kOffsetAnalogRightY] = kAnalogCenter;
    port.state[kOffsetSensorX] = kDefaultMotionX;
    port.state[kOffsetSensorY] = kDefaultMotionY;
    port.state[kOffsetSensorZ] = kDefaultMotionZ;
    port.state[kOffsetSensorG] = kDefaultMotionG;
}

void PadSystem::seed_host_input(Port& port) {
    // The reference builds a controller's input lists when it binds the device,
    // and both lists start at their neutral values: an AnalogStick defaults to
    // 128 (pad_types.h) and an AnalogSensor to the DEFAULT_MOTION_* resting
    // reading. Those neutral values reach the reported buffer through the
    // ordinary apply path on the first read, not through clear_pad_buffer.
    //
    // Note the two paths differ. A port with no controller yet has an
    // all-zero buffer, because `CellPadData data{}` is zero-initialized
    // (pad_types.h:551) and only clear_pad_buffer ever plants the resting
    // values in it.
    port.pending.fill(0);
    for (u32 offset = kOffsetAnalogRightX; offset <= kOffsetAnalogLeftY; ++offset) {
        port.pending[offset] = kAnalogCenter;
    }
    port.pending[kOffsetSensorX] = kDefaultMotionX;
    port.pending[kOffsetSensorY] = kDefaultMotionY;
    port.pending[kOffsetSensorZ] = kDefaultMotionZ;
    port.pending[kOffsetSensorG] = kDefaultMotionG;
}

u32 PadSystem::check_port(u32 port) const {
    // The order every port-addressed entry point uses, and it is observable: an
    // uninitialized system answers UNINITIALIZED even for port 999, because the
    // initialization test runs before the range test.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (!valid_port_number(port)) {
        return kErrorInvalidParameter;
    }
    if (!valid_clamped_port(port)) {
        return kErrorNoDevice;
    }
    const Port& p = ports_[port];
    if (p.fake || (reported_[port].port_status & kStatusConnected) == 0 || !p.connected) {
        return kErrorNoDevice;
    }
    return kErrorNone;
}

void PadSystem::notify_state_change(u32 port, u32 status) {
    // cellPad_NotifyStateChange, cellPad.cpp:213-250. A port outside the
    // clamped range is dropped, and a status that does not move the CONNECTED
    // bit is ignored outright -- so re-reporting the same connection never
    // raises ASSIGN_CHANGES.
    //
    // Both checks are currently shadowed: attach/detach are the only callers and
    // both already guard (attach returns false for a redundant CONNECTED,
    // detach always flips the bit). The duplicate is kept because it is the
    // upstream shape, and a future NotifyStateChange caller would otherwise
    // silently re-arm the sticky bit.
    if (port >= max_connect_clamped()) {
        return;
    }
    ReportedPort& info = reported_[port];
    const u32 old_status = info.port_status;
    if ((~(old_status ^ status) & kStatusConnected) != 0) {
        return;
    }
    const Port& p = ports_[port];
    info.port_status = status | kStatusAssignChanges;
    info.device_capability = p.device_capability;
    info.device_type = p.device_type;
    info.pclass_type = p.pclass_type;
    info.pclass_profile = p.pclass_profile;
    info.vendor_id = p.vendor_id;
    info.product_id = p.product_id;
}

bool PadSystem::attach(u32 port, u32 capability, u32 device_type, u32 pclass_type, u16 vendor_id,
                       u16 product_id) {
    // The range check comes first so a rejected attach leaves the port exactly
    // as it was rather than half-configured.
    if (port >= kCellMaxPads || port >= max_connect_clamped()) {
        return false;
    }
    const u32 status = kStatusConnected;
    const u32 old_status = reported_[port].port_status;
    if ((~(old_status ^ status) & kStatusConnected) != 0) {
        // Already reported as connected, so this is a redundant notification and
        // must not re-arm ASSIGN_CHANGES.
        return false;
    }

    Port& p = ports_[port];
    p.device_capability = capability;
    p.device_type = device_type;
    p.pclass_type = pclass_type;
    p.vendor_id = vendor_id;
    p.product_id = product_id;
    seed_host_input(p);
    p.connected = true;
    notify_state_change(port, status);
    return true;
}

void PadSystem::detach(u32 port) {
    if (port >= kCellMaxPads) {
        return;
    }
    ports_[port].connected = false;
    notify_state_change(port, kStatusDisconnected);
}

void PadSystem::press_button(u32 port, Digital1Button button, bool pressed, u16 pressure) {
    if (port >= kCellMaxPads) {
        return;
    }
    const u32 bit = static_cast<u32>(button);
    Port& p = ports_[port];
    if (pressed) {
        p.pending[kOffsetDigital1] |= static_cast<u16>(bit);
    } else {
        p.pending[kOffsetDigital1] &= static_cast<u16>(~bit);
    }
    const u32 press = press_offset_for(kDigital1Press, bit);
    if (press != 0) {
        p.pending[press] = pressure;
    }
}

void PadSystem::press_button(u32 port, Digital2Button button, bool pressed, u16 pressure) {
    if (port >= kCellMaxPads) {
        return;
    }
    const u32 bit = static_cast<u32>(button);
    Port& p = ports_[port];
    if (pressed) {
        p.pending[kOffsetDigital2] |= static_cast<u16>(bit);
    } else {
        p.pending[kOffsetDigital2] &= static_cast<u16>(~bit);
    }
    // Word 2's codes are 0x01..0x80.
    const u32 press = press_offset_for(kDigital2Press, bit);
    if (press != 0) {
        p.pending[press] = pressure;
    }
}

void PadSystem::set_stick(u32 port, Stick stick, u16 value) {
    if (port >= kCellMaxPads) {
        return;
    }
    ports_[port].pending[kStickOffset[static_cast<u32>(stick)]] = value;
}

void PadSystem::set_sensor(u32 port, Sensor sensor, u16 value) {
    if (port >= kCellMaxPads) {
        return;
    }
    ports_[port].pending[kSensorOffset[static_cast<u32>(sensor)]] = value;
}

void PadSystem::clear_pending_input(u32 port) {
    if (port >= kCellMaxPads) {
        return;
    }
    Port& p = ports_[port];
    p.pending.fill(0);
    p.pending[kOffsetAnalogLeftX] = kAnalogCenter;
    p.pending[kOffsetAnalogLeftY] = kAnalogCenter;
    p.pending[kOffsetAnalogRightX] = kAnalogCenter;
    p.pending[kOffsetAnalogRightY] = kAnalogCenter;
    p.pending[kOffsetSensorX] = kDefaultMotionX;
    p.pending[kOffsetSensorY] = kDefaultMotionY;
    p.pending[kOffsetSensorZ] = kDefaultMotionZ;
    p.pending[kOffsetSensorG] = kDefaultMotionG;
}

u32 PadSystem::clear_buf(u32 port) {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }
    Port& p = ports_[port];
    reset_buffer(p);
    p.buffer_cleared = true;
    // The host's input lists are deliberately left alone: clear_pad_buffer only
    // touches pad->data, so the next read re-applies whatever the controller is
    // currently reporting over the top of the cleared values.
    return kErrorNone;
}

bool PadSystem::apply_pending(Port& port, u32 setting) {
    // The body of the `else` branch at cellPad.cpp:388-537. The reference
    // iterates the host's live input lists, writing the digital words straight
    // through without change tracking and everything else through set_value.
    const u16 d1_initial = port.state[kOffsetDigital1];
    const u16 d2_initial = port.state[kOffsetDigital2];
    bool btn_changed = false;

    const auto set_value = [&btn_changed](u16& value, u16 new_value) {
        if (value != new_value) {
            btn_changed = true;
            value = new_value;
        }
    };

    // Sticks, then the pressure slots, matching the order the reference walks
    // its input lists in.
    for (u32 offset = kOffsetAnalogRightX; offset <= kOffsetAnalogLeftY; ++offset) {
        set_value(port.state[offset], port.pending[offset]);
    }
    for (u32 offset = kOffsetPressRight; offset <= kOffsetPressR2; ++offset) {
        set_value(port.state[offset], port.pending[offset]);
    }

    if (setting & kSettingSensorOn) {
        for (u32 offset = kOffsetSensorX; offset <= kOffsetSensorG; ++offset) {
            set_value(port.state[offset], port.pending[offset]);
        }
    }

    // The digital words are copied rather than tracked, so the reference
    // compares them once at the end against their pre-call values. That compare
    // is the only thing that can notice a digital bit moving.
    port.state[kOffsetDigital1] = port.pending[kOffsetDigital1];
    port.state[kOffsetDigital2] = port.pending[kOffsetDigital2];
    if (d1_initial != port.state[kOffsetDigital1] || d2_initial != port.state[kOffsetDigital2]) {
        btn_changed = true;
    }
    return btn_changed;
}

void PadSystem::fill_out(Port& port, u32 len, u32 setting) {
    // cellPad.cpp:570-596. The guest buffer is only filled as far as the
    // setting makes meaningful, and everything past that keeps whatever the
    // caller's own memory held. This model owns the buffer, so it is zeroed
    // first, which makes "untouched" well defined rather than whatever the
    // previous read happened to leave.
    port.out.fill(0);

    // Slot 0 is always zero and slot 1 carries the metadata: 0x7 in bits 7-4
    // and the length in halves, capped at 15.
    port.out[0] = 0;
    port.out[1] = static_cast<u16>((0x7u << 4) | std::min(len / 2, 15u));

    const u32 copy_end = (setting & kSettingPressOn) ? kLenChangePressOn : kLenChangeDefault;
    for (u32 i = kOffsetDigital1; i < copy_end; ++i) {
        port.out[i] = port.state[i];
    }

    if (len == kLenChangeSensorOn) {
        for (u32 i = kOffsetSensorX; i < kLenChangeSensorOn; ++i) {
            port.out[i] = port.state[i];
        }
    }
}

u32 PadSystem::read_data(u32 port, u64 now_ms) {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }

    Port& p = ports_[port];
    const u32 setting = port_setting_[port];

    // An intercepted system reports nothing at all (cellPad.cpp:362-366).
    if (system_info_ & kSysInfoIntercepted) {
        data_len_[port] = kLenNoChange;
        return kLenNoChange;
    }

    if (p.ldd) {
        // The LDD path takes its length from the setting and copies out of the
        // inserted buffer (cellPad.cpp:379-387). It has no resend window and
        // no change detection, so it reports on every call.
        const u32 len = (setting & kSettingSensorOn)  ? kLenChangeSensorOn
                        : (setting & kSettingPressOn) ? kLenChangePressOn
                                                      : kLenChangeDefault;
        // Slot 0 and slot 1 are copied *verbatim* here rather than regenerated.
        // The reference memcpies all `len` slots out of the inserted buffer and
        // returns before it ever reaches the block that writes 0x0 into slot 0 and
        // the 0x7<<4|len/2 metadata into slot 1 (cellPad.cpp:385 against :570-574).
        // That is the point of the LDD path: the guest-side library formats the
        // whole buffer, metadata included, and overwriting the first two slots here
        // would replace what it asked for with the model's own idea of the format.
        p.out.fill(0);
        for (u32 i = 0; i < len; ++i) {
            p.out[i] = p.ldd_data[i];
        }
        data_len_[port] = len;
        return len;
    }

    const bool btn_changed = apply_pending(p, setting);

    u32 len;
    if (setting & kSettingSensorOn) {
        // With sensors on, the reference re-reports on a ~10ms cadence even when
        // nothing moved, so a caller that only watches for changes still sees
        // fresh motion data.
        const bool resend =
            !p.last_report_valid || (now_ms - p.last_report_ms) >= kSensorResendMs;
        if (btn_changed || p.buffer_cleared || resend) {
            len = kLenChangeSensorOn;
            p.last_report_ms = now_ms;
            p.last_report_valid = true;
        } else {
            len = kLenNoChange;
        }
    } else if (btn_changed || p.buffer_cleared) {
        len = (setting & kSettingPressOn) ? kLenChangePressOn : kLenChangeDefault;
    } else {
        len = kLenNoChange;
    }

    p.buffer_cleared = false;
    data_len_[port] = len;

    if (len == kLenNoChange) {
        return len;
    }
    fill_out(p, len, setting);
    return len;
}

const std::array<u16, kPadMaxCodes>& PadSystem::out_data(u32 port) const {
    static const std::array<u16, kPadMaxCodes> empty{};
    return port < kCellMaxPads ? ports_[port].out : empty;
}

const std::array<u16, kPadMaxCodes>& PadSystem::state(u32 port) const {
    static const std::array<u16, kPadMaxCodes> empty{};
    return port < kCellMaxPads ? ports_[port].state : empty;
}

u32 PadSystem::set_port_setting(u32 port, u32 setting) {
    // cellPadSetPortSetting, cellPad.cpp:1036-1067. There is no mode-argument
    // check here and no capability is consulted, so this succeeds even for a
    // pad that cannot do the mode it is being told to do.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (!valid_port_number(port)) {
        return kErrorInvalidParameter;
    }
    if (port >= kPadMaxPortNum) {
        // "CELL_PAD_ERROR_NO_DEVICE is not returned in this case"
        // (cellPad.cpp:1050): a port past the setting range is a silent
        // success, not a missing device.
        return kErrorNone;
    }

    // Only the press and sensor bits are touched, by OR/AND rather than
    // assignment, so any other bit a caller passes is discarded.
    u32& current = port_setting_[port];
    if (setting & kSettingPressOn) {
        current |= kSettingPressOn;
    } else {
        current &= ~kSettingPressOn;
    }
    if (setting & kSettingSensorOn) {
        current |= kSettingSensorOn;
    } else {
        current &= ~kSettingSensorOn;
    }
    return kErrorNone;
}

u32 PadSystem::set_press_mode(u32 port, u32 mode) {
    // cellPadSetPressMode, cellPad.cpp:1123-1155.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (!valid_port_number(port) || mode > 1) {
        return kErrorInvalidParameter;
    }
    if (port >= kPadMaxPortNum) {
        return kErrorNone;
    }
    // Unlike set_port_setting, this consults the port's capability.
    if ((ports_[port].device_capability & kCapabilityPressMode) == 0) {
        return kErrorUnsupportedGamepad;
    }
    if (mode) {
        port_setting_[port] |= kSettingPressOn;
    } else {
        port_setting_[port] &= ~kSettingPressOn;
    }
    return kErrorNone;
}

u32 PadSystem::set_sensor_mode(u32 port, u32 mode) {
    // cellPadSetSensorMode, cellPad.cpp:1157-1189.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (!valid_port_number(port) || mode > 1) {
        return kErrorInvalidParameter;
    }
    if (port >= kPadMaxPortNum) {
        return kErrorNone;
    }
    if ((ports_[port].device_capability & kCapabilitySensorMode) == 0) {
        return kErrorUnsupportedGamepad;
    }
    if (mode) {
        port_setting_[port] |= kSettingSensorOn;
    } else {
        port_setting_[port] &= ~kSettingSensorOn;
    }
    return kErrorNone;
}

u32 PadSystem::info_press_mode(u32 port) const {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }
    return (ports_[port].device_capability & kCapabilityPressMode) ? 1u : 0u;
}

u32 PadSystem::info_sensor_mode(u32 port) const {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }
    return (ports_[port].device_capability & kCapabilitySensorMode) ? 1u : 0u;
}

u32 PadSystem::set_act_direct(u32 port, const std::array<u8, kPadActuatorMax>& motors) {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }
    // The reserved-bytes check upstream is gated on the SDK version, which is a
    // process property this model does not carry. Omitted rather than guessed.
    if ((ports_[port].device_capability & kCapabilityActuator) == 0) {
        return kErrorUnsupportedGamepad;
    }
    // motor[0] is the small motor, motor[1] the large one.
    ports_[port].motor = motors;
    return kErrorNone;
}

u32 PadSystem::get_capability_info(u32 port, std::array<u32, kPadMaxCapabilityInfo>& info) const {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }
    info.fill(0);
    info[0] = ports_[port].device_capability;
    return kErrorNone;
}

u32 PadSystem::get_raw_data(u32 port) const {
    if (const u32 err = check_port(port); err != kErrorNone) {
        return err;
    }
    // cellPad.cpp:837-839: the memcpy is commented out upstream, so a successful
    // call leaves the caller's buffer untouched.
    return kErrorNone;
}

u32 PadSystem::get_data_extra(u32 port, u64 now_ms) {
    const u32 len = read_data(port, now_ms);
    if (is_error(len)) {
        return len;
    }
    // A BD/CEC remote reports as standard here, with the two trailing slots
    // cleared (cellPad.cpp:855-864).
    ports_[port].out[24] = 0;
    ports_[port].out[25] = 0;
    return kErrorNone;
}

u32 PadSystem::get_info(u32& max_connect, u32& now_connect, u32& system_info_out,
                        std::array<u16, kCellMaxPads>& vendor_id,
                        std::array<u16, kCellMaxPads>& product_id,
                        std::array<u8, kCellMaxPads>& status) {
    // cellPadGetInfo, cellPad.cpp:911-954.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    max_connect = max_connect_; // unclamped, unlike GetInfo2
    system_info_out = system_info_;
    vendor_id.fill(0);
    product_id.fill(0);
    status.fill(0);

    u32 connected = 0;
    const u32 limit = max_connect_clamped();
    for (u32 i = 0; i < limit; ++i) {
        // Cleared *before* the copy, so the sticky bit never reaches the caller
        // and is gone for whichever query comes next.
        reported_[i].port_status &= ~kStatusAssignChanges;
        status[i] = static_cast<u8>(reported_[i].port_status);
        if ((reported_[i].port_status & kStatusConnected) == 0) {
            continue;
        }
        vendor_id[i] = reported_[i].vendor_id;
        product_id[i] = reported_[i].product_id;
        connected++;
    }
    now_connect = connected;
    return kErrorNone;
}

u32 PadSystem::get_info2(u32& max_connect, u32& now_connect, u32& system_info_out,
                         std::array<u32, kPadMaxPortNum>& port_status,
                         std::array<u32, kPadMaxPortNum>& port_setting_out,
                         std::array<u32, kPadMaxPortNum>& device_capability,
                         std::array<u32, kPadMaxPortNum>& device_type) {
    // cellPadGetInfo2, cellPad.cpp:956-1003.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    max_connect = max_connect_clamped(); // clamped, unlike GetInfo
    system_info_out = system_info_;
    port_status.fill(0);
    port_setting_out.fill(0);
    device_capability.fill(0);
    device_type.fill(0);

    u32 connected = 0;
    const u32 limit = max_connect_clamped();
    for (u32 i = 0; i < limit; ++i) {
        // Copied *before* the clear, so the sticky bit is visible in this query
        // and gone from the next one.
        port_status[i] = reported_[i].port_status;
        port_setting_out[i] = port_setting_[i];
        reported_[i].port_status &= ~kStatusAssignChanges;
        if ((reported_[i].port_status & kStatusConnected) == 0) {
            continue;
        }
        device_capability[i] = ports_[i].device_capability;
        device_type[i] = ports_[i].device_type;
        connected++;
    }
    now_connect = connected;
    return kErrorNone;
}

u32 PadSystem::ldd_register_controller() {
    // cellPadLddRegisterController, cellPad.cpp:1191-1214.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    const u32 limit = max_connect_clamped();
    for (u32 i = 0; i < limit; ++i) {
        if (ports_[i].ldd) {
            continue;
        }
        ports_[i].ldd = true;
        ports_[i].ldd_data.fill(0);
        port_setting_[i] = 0;
        // The handle is the port number, so the caller reads data from the same
        // port it registered on.
        attach(i, ports_[i].device_capability, kDevTypeLdd, ports_[i].pclass_type);
        return i;
    }
    return kErrorTooManyDevices;
}

u32 PadSystem::ldd_data_insert(s32 handle, const std::array<u16, kPadMaxCodes>& data) {
    // cellPadLddDataInsert, cellPad.cpp:1216-1239.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (handle < 0 || static_cast<u32>(handle) >= kCellMaxPads) {
        return kErrorInvalidParameter;
    }
    if (!ports_[handle].ldd) {
        return kErrorNoDevice;
    }
    ports_[handle].ldd_data = data;
    return kErrorNone;
}

u32 PadSystem::ldd_get_port_no(s32 handle) const {
    // cellPadLddGetPortNo, cellPad.cpp:1241-1263. FATAL rather than NO_DEVICE
    // for a non-LDD handle, which is what makes this one inconsistent with its
    // siblings.
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (handle < 0 || static_cast<u32>(handle) >= kCellMaxPads) {
        return kErrorInvalidParameter;
    }
    if (!ports_[handle].ldd) {
        return kErrorFatal;
    }
    return static_cast<u32>(handle);
}

u32 PadSystem::ldd_unregister_controller(s32 handle) {
    if (max_connect_ == 0) {
        return kErrorUninitialized;
    }
    if (handle < 0 || static_cast<u32>(handle) >= kCellMaxPads) {
        return kErrorInvalidParameter;
    }
    // cellPad.cpp:1282-1283 checks the LDD flag separately from the range and
    // answers NO_DEVICE. The range check above is against the whole pad table,
    // so a valid port that simply is not an LDD controller lands here.
    if (!ports_[handle].ldd) {
        return kErrorNoDevice;
    }
    ports_[handle].ldd = false;
    detach(static_cast<u32>(handle));
    return kErrorNone;
}

} // namespace cellforge::pad
