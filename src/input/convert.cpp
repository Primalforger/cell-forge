#include "convert.h"

#include <algorithm>
#include <cmath>

namespace cellforge::input {

namespace {

// The reference centres every motion conversion on a literal 512
// (set_raw_orientation, PadHandler.cpp:935-941), including the Y axis whose
// resting value is 399 -- because 399 *is* -1G on that scale, not a separate
// centre. pad::kDefaultMotionY is the resting value, not the centre.
constexpr f32 kMotionCenter = 512.0f;

// PadHandler.cpp:941 reads the gyro as (raw - 512) / (123.f / 90.f), i.e. 90
// degrees per second spans 123 counts.
constexpr f32 kGyroCountsPerDegS = 123.0f / 90.0f;

} // namespace

f32 scaled_input(f32 raw, f32 minimum, f32 maximum, f32 deadzone, f32 range) {
    if (deadzone > 0 && deadzone > minimum) {
        minimum = deadzone;
    }

    const f32 val = (std::max(minimum, std::min(raw, maximum)) - minimum) / (maximum - minimum);
    return range * val;
}

f32 scaled_axis_input(f32 raw, f32 minimum, f32 maximum, f32 deadzone, f32 range) {
    f32 val = (std::max(minimum, std::min(raw, maximum)) - minimum) / (maximum - minimum);

    if (deadzone > 0) {
        // The deadzone is expressed in the axis's own units, so bring it into the
        // half-range it is about to be applied over.
        val -= 0.5f;
        deadzone = std::max(0.0f, std::min(1.0f, deadzone / maximum)) / 2.0f;

        if (val >= 0.0f) {
            val = scaled_input(val, 0.0f, 0.5f, deadzone, 0.5f);
        } else {
            val = scaled_input(std::abs(val), 0.0f, 0.5f, deadzone, 0.5f) * -1.0f;
        }

        val += 0.5f;
    }

    return (2.0f * range * val) - range;
}

u16 convert_axis(f32 value) {
    return static_cast<u16>((value + 1.0) * (255.0 / 2.0));
}

u16 clamp_0_to_255(f32 value) {
    return static_cast<u16>(std::clamp(value, 0.0f, 255.0f));
}

u16 clamp_0_to_1023(f32 value) {
    return static_cast<u16>(std::clamp(value, 0.0f, 1023.0f));
}

s32 multiplied_input(s32 raw, s32 percent) {
    return (percent * raw) / 100;
}

u16 normalize_stick_input(u16 raw, s32 threshold, s32 percent, bool ignore_threshold, u32 thumb_max) {
    const s32 scaled_value = multiplied_input(raw, percent);
    if (ignore_threshold) {
        threshold = 0;
    }
    return static_cast<u16>(scaled_input(static_cast<f32>(scaled_value), 0.0f, static_cast<f32>(thumb_max),
                                         static_cast<f32>(threshold)));
}

u16 normalize_trigger_input(u16 value, u32 threshold, u32 trigger_min, u32 trigger_max) {
    if (value <= threshold || threshold >= trigger_max) {
        return 0;
    }
    return static_cast<u16>(scaled_input(static_cast<f32>(value), static_cast<f32>(trigger_min),
                                         static_cast<f32>(trigger_max), static_cast<f32>(threshold)));
}

u16 normalize_directed_input(s32 raw, s32 threshold, s32 maximum) {
    if (threshold >= maximum || maximum <= 0 || raw < 0) {
        return 0;
    }
    return static_cast<u16>(scaled_input(static_cast<f32>(raw), 0.0f, static_cast<f32>(maximum),
                                         static_cast<f32>(threshold)));
}

std::pair<u16, u16> normalize_stick_deadzone(s32 in_x, s32 in_y, u32 deadzone, u32 anti_deadzone,
                                             u32 thumb_max) {
    // The /255 here is hardcoded in the reference, while thumb_max is used only
    // to express the deadzone as a fraction of travel. So a thumb_max other than
    // 255 rescales the deadzone without rescaling the travel, which is a quirk
    // rather than a mistake, but it is what the reference does.
    f32 x = static_cast<f32>(in_x) / 255.0f;
    f32 y = static_cast<f32>(in_y) / 255.0f;

    const f32 mag = std::min(std::sqrt(x * x + y * y), 1.0f);

    if (mag > 0.0f) {
        const f32 dz_max = static_cast<f32>(thumb_max);
        const f32 dz = static_cast<f32>(deadzone) / dz_max;
        const f32 anti_dz = static_cast<f32>(anti_deadzone) / dz_max;

        f32 pos;
        if (dz <= 0.0f || mag > dz) {
            // `range` cannot be zero on this path: mag is clamped to <= 1, so
            // mag > dz implies dz < 1. The full-deadzone case falls to the else.
            const f32 range = 1.0f - dz;
            pos = std::lerp(anti_dz, 1.0f, (mag - dz) / range);
        } else {
            pos = std::lerp(0.0f, anti_dz, mag / dz);
        }

        // One scale for both components, which is what keeps the gate a circle.
        const f32 scale = pos / mag;
        x *= scale;
        y *= scale;
    }

    return {convert_axis(x), convert_axis(y)};
}

void convert_to_squircle_point(u16& x, u16& y, u32 squircle_factor) {
    if (!squircle_factor) {
        return;
    }

    constexpr f32 radius = 127.5f;
    const f32 fx = (static_cast<f32>(x) - radius) / radius;
    const f32 fy = (static_cast<f32>(y) - radius) / radius;

    const f32 angle = std::atan2(fy, fx);
    const f32 distance = std::min(1.0f, std::sqrt(fx * fx + fy * fy));

    // sin^2(2*angle) peaks on the diagonals, which is where a squircle bulges
    // past a circle. The higher the factor, the more it bulges.
    const f32 s = std::sin(2.0f * angle);
    const f32 new_len = (1.0f + (s * s) / (static_cast<f32>(squircle_factor) / 1000.0f)) * distance;

    // The whole scaled value is rounded, not the normalized coordinate before the
    // radius is applied -- rounding first quantizes the point onto whole units and
    // then rescales, which lands it somewhere else entirely.
    x = clamp_0_to_255(std::round((new_len * std::cos(angle) + 1.0f) * radius));
    y = clamp_0_to_255(std::round((new_len * std::sin(angle) + 1.0f) * radius));
}

f32 accel_raw_to_g(u16 raw) {
    return (static_cast<f32>(raw) - kMotionCenter) / static_cast<f32>(pad::kMotionOneG);
}

u16 accel_g_to_raw(f32 g) {
    return clamp_0_to_1023(kMotionCenter + g * static_cast<f32>(pad::kMotionOneG));
}

f32 gyro_raw_to_deg_s(u16 raw) {
    return (static_cast<f32>(raw) - kMotionCenter) / kGyroCountsPerDegS;
}

u16 gyro_deg_s_to_raw(f32 deg_s) {
    return clamp_0_to_1023(kMotionCenter + deg_s * kGyroCountsPerDegS);
}

} // namespace cellforge::input
