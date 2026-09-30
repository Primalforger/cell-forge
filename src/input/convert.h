#pragma once

#include <cstdint>
#include <utility>

#include "../pad/pad.h"

// ---------------------------------------------------------------------------
// Input normalization, ported from RPCS3 `Emu/Io/PadHandler.cpp` and the motion
// unit relations in `set_raw_orientation` (PadHandler.cpp:926).
//
// This sits between a device's raw reports and the u16 slots the pad model
// reads. It lives here rather than in the pad model because it is a property of
// the *controller*, not of the port: two pads on two ports want different
// deadzones, and a trigger and a stick do not even share a range. The pad model
// is told a final value and never learns where it came from.
// ---------------------------------------------------------------------------

namespace cellforge::input {

using f32 = float;
using s16 = std::int16_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;

// Travel limits, the defaults every evdev handler starts from
// (evdev_joystick_handler.cpp:54-56).
inline constexpr u32 kThumbMax = 255;
inline constexpr u32 kTriggerMin = 0;
inline constexpr u32 kTriggerMax = 255;

// The DS3's motion slots are 0..1023, which is the range Clamp0To1023 exists to
// hold them to.
inline constexpr u16 kMotionMax = 1023;

// Host motion axes are fixed point: milli-g, and milli-degrees-per-second for
// the gyro. Integer all the way to the pad model, as everything else here is.
inline constexpr f32 kMotionUnitScale = 1000.0f;

// PadHandlerBase::ScaledInput (PadHandler.cpp:57).
//
// What the deadzone does is the part worth stating plainly: it raises
// `minimum` to the deadzone and then *rescales* what is left back out to
// [0, range]. It is not subtracted from the output. So a value sitting exactly
// on the deadzone reads 0, and full travel still reads `range` -- which is what
// keeps a trigger usable once it is past its threshold instead of permanently
// short of the top of the range.
f32 scaled_input(f32 raw, f32 minimum, f32 maximum, f32 deadzone, f32 range = 255.0f);

// PadHandlerBase::ScaledAxisInput (PadHandler.cpp:72). The same idea for a
// bipolar axis: each half is rescaled about its own centre and then reflected
// back, so a deadzone costs travel at both ends symmetrically.
f32 scaled_axis_input(f32 raw, f32 minimum, f32 maximum, f32 deadzone, f32 range = 255.0f);

// PadHandlerBase::ConvertAxis (PadHandler.cpp:179). [-1, 1] into [0, 255].
//
// The multiply truncates, so a *centred* axis is 127, not 128. That is one of
// two places the reference's stick range disagrees with itself; the other is the
// resting value a cleared buffer holds, which is pad::kAnalogCenter (128). A
// stick that has been moved and returned reads 127, while a stick that has never
// been touched reads 128, and a game watching for that difference sees a change
// where a player would see nothing.
u16 convert_axis(f32 value);

// PadHandlerBase::Clamp0To255 / Clamp0To1023 (PadHandler.cpp:169,174). Both
// truncate rather than round.
u16 clamp_0_to_255(f32 value);
u16 clamp_0_to_1023(f32 value);

// PadHandlerBase::MultipliedInput (PadHandler.cpp:52): a percentage gain, not a
// multiplier. 100 is the identity, which is why the reference's own default is
// 100 rather than 1.
s32 multiplied_input(s32 raw, s32 percent);

// PadHandlerBase::NormalizeStickInput (PadHandler.cpp:124).
u16 normalize_stick_input(u16 raw, s32 threshold, s32 percent = 100, bool ignore_threshold = false,
                          u32 thumb_max = kThumbMax);

// PadHandlerBase::NormalizeTriggerInput (PadHandler.cpp:104).
//
// Note the early-out is a different rule from scaled_input's deadzone: a raw at
// or below the threshold reads 0 outright, and a threshold at or past the
// trigger's maximum silences the trigger completely. Both still leave "exactly
// at the threshold is 0" true, so the rescale is not what makes that case work.
u16 normalize_trigger_input(u16 value, u32 threshold, u32 trigger_min = kTriggerMin,
                            u32 trigger_max = kTriggerMax);

// PadHandlerBase::NormalizeDirectedInput (PadHandler.cpp:114). Directional
// controls rather than triggers, so it also refuses a negative raw.
u16 normalize_directed_input(s32 raw, s32 threshold, s32 maximum);

// PadHandlerBase::NormalizeStickDeadzone (PadHandler.cpp:136).
//
// Radial, not per-axis, and that is the whole reason it is written this way:
// the magnitude is rescaled and *both* components are then scaled by the same
// factor, so the stick traces a circle at the edge of the deadzone instead of a
// square. `anti_deadzone` reintroduces gain inside it, so the centre is stiff
// rather than dead.
std::pair<u16, u16> normalize_stick_deadzone(s32 in_x, s32 in_y, u32 deadzone, u32 anti_deadzone,
                                             u32 thumb_max = kThumbMax);

// PadHandlerBase::ConvertToSquirclePoint (PadHandler.cpp:184). `factor` is the
// config's 0..1000 percent and 0 is a no-op. The reference reads the centre as
// 127.5 here, the same half-step convert_axis disagrees about.
void convert_to_squircle_point(u16& x, u16& y, u32 squircle_factor);

// The reference reads physical units back *out* of these slots
// (set_raw_orientation, PadHandler.cpp:926), so these put them in. The round trip
// is exact, which is what lets a host axis be declared in physical units and
// still land on the value the reference would have produced.
f32 accel_raw_to_g(u16 raw);
u16 accel_g_to_raw(f32 g);
f32 gyro_raw_to_deg_s(u16 raw);
u16 gyro_deg_s_to_raw(f32 deg_s);

} // namespace cellforge::input
