#pragma once

#include <array>
#include <cstdint>

// ---------------------------------------------------------------------------
// The `cellPad*` state model (RPCS3 `Emu/Cell/Modules/cellPad.cpp`,
// `Emu/Cell/Modules/cellPad.h`, `Emu/Io/pad_types.h`).
//
// There is no LV2 syscall in the pad path. RPCS3 implements `cellPad*` as a
// native host module and `cellPadGetData` reads a host-side pad thread
// directly, so a guest reaches this model by calling into `libpad.sprx` and
// not through the kernel's syscall table. Nothing here is wired to a dispatch
// layer, deliberately: the state and its rules are worth having testable on
// their own, and how a guest call would arrive is a separate decision.
//
// What is modelled is the state machine those entry points drive: the init/end
// lifecycle, the port and error ordering every one of them shares, the
// `CellPadData` layout rules, and the press/sensor mode transitions.
//
// Two things are deliberately absent, both device specifics with no controller
// behind them:
//   - the skateboard "piggyback" rescaling (`use_piggyback` in `pad_get_data`),
//     which only fires for `CELL_PAD_PCLASS_TYPE_SKATEBOARD` and only remaps
//     press values for an emulated board;
//   - the pclass-specific fields at offsets 24+ (guitar, drum, DJ, dancemat),
//     which `pad_get_data` writes from a per-class table.
// ---------------------------------------------------------------------------

namespace cellforge::pad {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;

// --- Sizes and limits (pad_types.h:340-347) ---------------------------------

inline constexpr u32 kCellMaxPads = 127;  // highest addressable pad number
inline constexpr u32 kPadMaxPortNum = 7; // ports carrying a per-port setting
inline constexpr u32 kPadMaxCodes = 64;  // u16 slots in CellPadData::button
inline constexpr u32 kPadMaxCapabilityInfo = 32;
inline constexpr u32 kPadActuatorMax = 2;

// --- Length codes (cellPad.h:26-33) -----------------------------------------
//
// Not a byte count: a sentinel saying how far into `button[]` is meaningful.

inline constexpr u32 kLenNoChange = 0;
inline constexpr u32 kLenChangeDefault = 8;
inline constexpr u32 kLenChangePressOn = 20;
inline constexpr u32 kLenChangeSensorOn = 24;

// Errors all sit at 0x8012_xxxx, so any return at or above this is a failure
// rather than a length or a value.
inline constexpr u32 kErrorBase = 0x80120000;

// --- Button slots (pad_types.h:249-276) -------------------------------------

inline constexpr u32 kOffsetDigital1 = 2;
inline constexpr u32 kOffsetDigital2 = 3;
inline constexpr u32 kOffsetAnalogRightX = 4;
inline constexpr u32 kOffsetAnalogRightY = 5;
inline constexpr u32 kOffsetAnalogLeftX = 6;
inline constexpr u32 kOffsetAnalogLeftY = 7;
inline constexpr u32 kOffsetPressRight = 8;
inline constexpr u32 kOffsetPressLeft = 9;
inline constexpr u32 kOffsetPressUp = 10;
inline constexpr u32 kOffsetPressDown = 11;
inline constexpr u32 kOffsetPressTriangle = 12;
inline constexpr u32 kOffsetPressCircle = 13;
inline constexpr u32 kOffsetPressCross = 14;
inline constexpr u32 kOffsetPressSquare = 15;
inline constexpr u32 kOffsetPressL1 = 16;
inline constexpr u32 kOffsetPressR1 = 17;
inline constexpr u32 kOffsetPressL2 = 18;
inline constexpr u32 kOffsetPressR2 = 19;
inline constexpr u32 kOffsetSensorX = 20;
inline constexpr u32 kOffsetSensorY = 21;
inline constexpr u32 kOffsetSensorZ = 22;
inline constexpr u32 kOffsetSensorG = 23;

// --- Neutral values (pad_types.h:355-361) ------------------------------------
//
// A cleared buffer is not all zeros: sticks rest at mid-travel and the
// accelerometer rests with 1G on Y.

inline constexpr u16 kAnalogCenter = 128;
inline constexpr u16 kMotionOneG = 113;
inline constexpr u16 kDefaultMotionX = 512;
inline constexpr u16 kDefaultMotionY = 399; // 512 - 113
inline constexpr u16 kDefaultMotionZ = 512;
inline constexpr u16 kDefaultMotionG = 512;

// --- Errors (cellPad.h:7-19) -------------------------------------------------

inline constexpr u32 kErrorNone = 0;
inline constexpr u32 kErrorFatal = 0x80121101;
inline constexpr u32 kErrorInvalidParameter = 0x80121102;
inline constexpr u32 kErrorAlreadyInitialized = 0x80121103;
inline constexpr u32 kErrorUninitialized = 0x80121104;
inline constexpr u32 kErrorResourceAllocationFailed = 0x80121105;
inline constexpr u32 kErrorDataReadFailed = 0x80121106;
inline constexpr u32 kErrorNoDevice = 0x80121107;
inline constexpr u32 kErrorUnsupportedGamepad = 0x80121108;
inline constexpr u32 kErrorTooManyDevices = 0x80121109;
inline constexpr u32 kErrorEbusy = 0x8012110a;

// --- Port settings (pad_types.h:90-97) ---------------------------------------

inline constexpr u32 kSettingLdd = 0x00000001; // noted speculative upstream
inline constexpr u32 kSettingPressOn = 0x00000002;
inline constexpr u32 kSettingSensorOn = 0x00000004;
inline constexpr u32 kSettingPressOff = 0x00000000;
inline constexpr u32 kSettingSensorOff = 0x00000000;

// --- Port status (pad_types.h:74-82) -----------------------------------------

inline constexpr u32 kStatusDisconnected = 0x00000000;
inline constexpr u32 kStatusConnected = 0x00000001;
inline constexpr u32 kStatusAssignChanges = 0x00000002;
inline constexpr u32 kStatusCustomController = 0x00000004;

// --- Device capability (pad_types.h:129-136) ---------------------------------

inline constexpr u32 kCapabilityPs3Conformity = 0x00000001;
inline constexpr u32 kCapabilityPressMode = 0x00000002;
inline constexpr u32 kCapabilitySensorMode = 0x00000004;
inline constexpr u32 kCapabilityHpAnalogStick = 0x00000008;
inline constexpr u32 kCapabilityActuator = 0x00000010;

// --- Device type (pad_types.h:138-143) ---------------------------------------

inline constexpr u32 kDevTypeStandard = 0;
inline constexpr u32 kDevTypeBdRemocon = 4;
inline constexpr u32 kDevTypeLdd = 5;

// --- Class type (pad_types.h:145-155) ----------------------------------------

inline constexpr u32 kPclassTypeStandard = 0x00;
inline constexpr u32 kPclassTypeGuitar = 0x01;
inline constexpr u32 kPclassTypeDrum = 0x02;
inline constexpr u32 kPclassTypeDj = 0x03;
inline constexpr u32 kPclassTypeDancemat = 0x04;
inline constexpr u32 kPclassTypeNavigation = 0x05;
inline constexpr u32 kPclassTypeSkateboard = 0x8001;

// --- System info (pad_types.h:79) ---------------------------------------------

// While set, reads report no change rather than the live buffer.
inline constexpr u32 kSysInfoIntercepted = 0x00000001;

// The sensor window. With sensors on, the reference re-reports every ~10ms even
// when nothing moved, matching observed DualShock 3 behaviour.
inline constexpr u64 kSensorResendMs = 10;

// The two digital words have separate bit assignments and the values overlap
// across them -- CELL_PAD_CTRL_START is 0x08 in word 1 and CELL_PAD_CTRL_L1 is
// also 0x08 in word 2. The reference gets away with two switches over one
// offset enum; a caller of this model cannot, so the word is part of the type
// and the two enums are separate. What each name maps to is unchanged.

enum class Digital1Button : u32 {
    Select = 0x00000001,
    L3 = 0x00000002,
    R3 = 0x00000004,
    Start = 0x00000008,
    Up = 0x00000010,
    Right = 0x00000020,
    Down = 0x00000040,
    Left = 0x00000080,
    Ps = 0x00000100,
};

enum class Digital2Button : u32 {
    L2 = 0x00000001,
    R2 = 0x00000002,
    L1 = 0x00000004,
    R1 = 0x00000008,
    Triangle = 0x00000010,
    Circle = 0x00000020,
    Cross = 0x00000040,
    Square = 0x00000080,
};

enum class Stick : u32 { LeftX, LeftY, RightX, RightY };
enum class Sensor : u32 { X, Y, Z, G };

// The per-port state the firmware was last told about, mirroring
// `pad_data_internal` (cellPad.h:42-53). `port_status` carries a sticky
// ASSIGN_CHANGES bit that a query clears.
struct ReportedPort {
    u16 vendor_id = 0;
    u16 product_id = 0;
    u32 port_status = kStatusDisconnected;
    u32 device_capability = 0;
    u32 device_type = 0;
    u32 pclass_type = 0;
    u32 pclass_profile = 0;
};

// A controller plugged into a port.
//
// `state` is the live internal buffer, always fully populated, and is what
// change detection compares against. `out` is what a read hands the caller,
// only as far as the port's setting says is meaningful.
//
// `pending` is what the host has most recently asked for. It is applied at read
// time rather than on input, which is what makes a change made and undone
// between two reads correctly report as no change at all.
struct Port {
    bool connected = false;
    bool fake = false; // captured by usbd/gem; must not answer as a pad
    u32 device_capability = 0;
    u32 device_type = kDevTypeStandard;
    u32 pclass_type = kPclassTypeStandard;
    u32 pclass_profile = 0;
    u16 vendor_id = 0;
    u16 product_id = 0;

    std::array<u16, kPadMaxCodes> state{};
    std::array<u16, kPadMaxCodes> out{};
    std::array<u16, kPadMaxCodes> pending{};

    // Set until a read consumes it, forcing that read to report a change. It
    // starts true (pad_types.h:504), so the first read always does.
    bool buffer_cleared = true;
    u64 last_report_ms = 0;
    bool last_report_valid = false;

    bool ldd = false;
    std::array<u16, kPadMaxCodes> ldd_data{};

    std::array<u8, kPadActuatorMax> motor{};
};

// One `libpad` state.
class PadSystem {
public:
    // cellPadInit. Rejects a second init before looking at max_connect, and
    // only accepts 1..kCellMaxPads. Leaves every port setting at off/off and
    // the reported state empty.
    u32 init(u32 max_connect);
    // cellPadEnd. The one place that reports already-stopped.
    u32 end();

    // Clamped port count: `max_connect` capped at kPadMaxPortNum, which is what
    // every per-port loop and port-status check uses.
    u32 max_connect_clamped() const;

    bool initialized() const { return max_connect_ != 0; }
    u32 max_connect() const { return max_connect_; }
    u32 port_setting(u32 port) const;
    u32 system_info() const { return system_info_; }
    void set_system_info(u32 info) { system_info_ = info; }

    // ReportedPort access, and the plug/unplug pair. A connection *transition*
    // is what raises ASSIGN_CHANGES, and only inside the clamped range -- the
    // reference drops notifications beyond it.
    const ReportedPort& reported(u32 port) const;
    bool attach(u32 port, u32 capability, u32 device_type = kDevTypeStandard,
                u32 pclass_type = kPclassTypeStandard, u16 vendor_id = 0, u16 product_id = 0);
    void detach(u32 port);
    // A fake pad is one that exists to feed usbd, gem and move input capture
    // without also answering as a pad, so every entry point reports it as
    // NO_DEVICE even though it is attached and looks connected.
    void set_fake(u32 port, bool fake) {
        if (port < kCellMaxPads) {
            ports_[port].fake = fake;
        }
    }

    // Host input. Recorded, not applied: values land in the reported buffer at
    // the next read, so change detection sees a real transition.
    void press_button(u32 port, Digital1Button button, bool pressed, u16 pressure = 0);
    void press_button(u32 port, Digital2Button button, bool pressed, u16 pressure = 0);
    void set_stick(u32 port, Stick stick, u16 value);
    void set_sensor(u32 port, Sensor sensor, u16 value);
    void clear_pending_input(u32 port);

    // cellPadClearBuf: zeroes the internal buffer but restores the neutral
    // stick and accelerometer readings, and forces the next read to report.
    u32 clear_buf(u32 port);

    // cellPadGetData. Returns a length code, not a byte count; `out_data(port)`
    // holds the buffer it refers to. `now_ms` drives the sensor resend window,
    // so callers own the clock and tests stay deterministic.
    u32 read_data(u32 port, u64 now_ms);
    // These three are the accessors a caller reaches for after a validated call.
    // They were direct `ports_[port]` indexes, which is fine for a port a
    // validation already passed and undefined behaviour for anything else; they
    // now answer empty rather than reading off the end of a 127-entry array.
    const std::array<u16, kPadMaxCodes>& out_data(u32 port) const;
    const std::array<u16, kPadMaxCodes>& state(u32 port) const;
    u32 data_len(u32 port) const { return port < kCellMaxPads ? data_len_[port] : 0; }

    // cellPadSetPortSetting: ORs/ANDs only the press and sensor bits, consults
    // no capability, and returns success for any port past kPadMaxPortNum
    // rather than a no-device error.
    u32 set_port_setting(u32 port, u32 setting);
    // cellPadSetPressMode / SetSensorMode. Unlike SetPortSetting these reject
    // pads that cannot do the mode.
    u32 set_press_mode(u32 port, u32 mode);
    u32 set_sensor_mode(u32 port, u32 mode);
    // cellPadInfoPressMode / InfoSensorMode. Return 1 or 0 as the *value*, not
    // an error, once the port checks pass.
    u32 info_press_mode(u32 port) const;
    u32 info_sensor_mode(u32 port) const;

    // cellPadSetActDirect. `motors` is {small, large}, the struct's own order.
    u32 set_act_direct(u32 port, const std::array<u8, kPadActuatorMax>& motors);
    std::array<u8, kPadActuatorMax> motor(u32 port) const {
        return port < kCellMaxPads ? ports_[port].motor : std::array<u8, kPadActuatorMax>{};
    }

    // cellPadGetCapabilityInfo: info[0] is the device capability mask.
    u32 get_capability_info(u32 port, std::array<u32, kPadMaxCapabilityInfo>& info) const;
    // cellPadGetRawData: validated, but upstream writes nothing -- the memcpy
    // is commented out at cellPad.cpp:838.
    u32 get_raw_data(u32 port) const;
    // cellPadGetDataExtra: a read, plus a forced standard device type and two
    // cleared trailing slots for a BD remote.
    u32 get_data_extra(u32 port, u64 now_ms);

    // cellPadGetInfo. Reports the *unclamped* max_connect and clears
    // ASSIGN_CHANGES before copying, so the bit never appears in the output.
    u32 get_info(u32& max_connect, u32& now_connect, u32& system_info_out,
                 std::array<u16, kCellMaxPads>& vendor_id,
                 std::array<u16, kCellMaxPads>& product_id,
                 std::array<u8, kCellMaxPads>& status);
    // cellPadGetInfo2. Clamps max_connect and copies the status *before*
    // clearing, so the bit is visible on the first query after a change and
    // gone from the next one.
    u32 get_info2(u32& max_connect, u32& now_connect, u32& system_info_out,
                  std::array<u32, kPadMaxPortNum>& port_status,
                  std::array<u32, kPadMaxPortNum>& port_setting_out,
                  std::array<u32, kPadMaxPortNum>& device_capability,
                  std::array<u32, kPadMaxPortNum>& device_type);

    // The LDD path. Register hands back the port it allocated, and that port's
    // reads are served from inserted data instead of the live buffer.
    u32 ldd_register_controller();
    u32 ldd_data_insert(s32 handle, const std::array<u16, kPadMaxCodes>& data);
    // A non-LDD handle is FATAL here, not NO_DEVICE -- an upstream inconsistency
    // its own author flagged (cellPad.cpp:1258-1259). Reproduced deliberately.
    u32 ldd_get_port_no(s32 handle) const;
    // Unregister answers NO_DEVICE for the same case (cellPad.cpp:1282-1283),
    // so these two siblings genuinely differ.
    u32 ldd_unregister_controller(s32 handle);

    // The shared prologue every port-addressed entry point validates against,
    // in this order. The order is observable: an uninitialized system reports
    // UNINITIALIZED even for a port number that is out of range, and a
    // disconnected pad inside the range reports NO_DEVICE.
    u32 check_port(u32 port) const;
    // Port addressable at all (0..kCellMaxPads-1), for the checks that run
    // before the clamped-range test.
    static bool valid_port_number(u32 port) { return port < kCellMaxPads; }
    // Inside the clamped range, for the checks that run after it.
    bool valid_clamped_port(u32 port) const { return port < max_connect_clamped(); }

private:
    // Applies `pending` to `state`, reporting whether anything moved. Mirrors
    // the reference's two digital switch statements plus its final
    // digital-word compare, which is the only thing that notices a digital bit
    // changing.
    bool apply_pending(Port& port, u32 setting);
    void reset_buffer(Port& port);
    // Gives a freshly bound controller the neutral input values the reference
    // builds its input lists with.
    void seed_host_input(Port& port);
    // The reported-buffer rules, cellPad.cpp:570-596.
    void fill_out(Port& port, u32 len, u32 setting);
    void notify_state_change(u32 port, u32 status);

    u32 max_connect_ = 0;
    u32 system_info_ = 0;
    std::array<u32, kPadMaxPortNum> port_setting_{};
    std::array<ReportedPort, kPadMaxPortNum> reported_{};
    std::array<Port, kCellMaxPads> ports_{};
    std::array<u32, kCellMaxPads> data_len_{};
};

} // namespace cellforge::pad
