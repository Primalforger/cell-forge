#include <gtest/gtest.h>

#include "convert.h"

namespace cellforge::input {
namespace {

// ---------------------------------------------------------------------------
// ScaledInput: the deadzone is a rescale, not a subtraction
// ---------------------------------------------------------------------------

TEST(InputScaledInput, IsLinearWithoutADeadzone) {
    EXPECT_FLOAT_EQ(scaled_input(0.0f, 0.0f, 255.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(scaled_input(255.0f, 0.0f, 255.0f, 0.0f), 255.0f);
    EXPECT_FLOAT_EQ(scaled_input(127.5f, 0.0f, 255.0f, 0.0f), 127.5f);
}

TEST(InputScaledInput, RescalesPastTheDeadzoneRatherThanSubtractingIt) {
    // This is the one that is easy to get backwards, so it is worth being
    // explicit about why it matters. The deadzone *raises the minimum* and the
    // rest is stretched back out, so a value at the deadzone is 0 and full travel
    // still reaches the full range. Subtracting it instead would cap the top of
    // the range below `range`, and a trigger would feel like it topped out early.
    EXPECT_FLOAT_EQ(scaled_input(50.0f, 0.0f, 255.0f, 50.0f), 0.0f);
    EXPECT_FLOAT_EQ(scaled_input(255.0f, 0.0f, 255.0f, 50.0f), 255.0f);
    EXPECT_FLOAT_EQ(scaled_input(152.5f, 0.0f, 255.0f, 50.0f), 127.5f);
}

TEST(InputScaledInput, ClampsOutsideItsRange) {
    EXPECT_FLOAT_EQ(scaled_input(-10.0f, 0.0f, 255.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(scaled_input(300.0f, 0.0f, 255.0f, 0.0f), 255.0f);
}

TEST(InputScaledInput, ADeadzoneBelowTheMinimumIsIgnored) {
    // The reference only raises the minimum when the deadzone is *greater* than
    // it, so a deadzone under the minimum changes nothing.
    EXPECT_FLOAT_EQ(scaled_input(10.0f, 5.0f, 255.0f, 5.0f), scaled_input(10.0f, 5.0f, 255.0f, 0.0f));
}

TEST(InputScaledInput, HonoursANonDefaultRange) {
    // Motion slots are 0..1023 rather than 0..255, and they come through here.
    EXPECT_FLOAT_EQ(scaled_input(0.0f, 0.0f, 1023.0f, 0.0f, 1023.0f), 0.0f);
    EXPECT_FLOAT_EQ(scaled_input(1023.0f, 0.0f, 1023.0f, 0.0f, 1023.0f), 1023.0f);
}

// ---------------------------------------------------------------------------
// ScaledAxisInput: a bipolar axis with a symmetric deadzone
// ---------------------------------------------------------------------------

TEST(InputScaledAxisInput, IsSymmetricAboutZero) {
    EXPECT_FLOAT_EQ(scaled_axis_input(0.0f, -1.0f, 1.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(scaled_axis_input(1.0f, -1.0f, 1.0f, 0.0f), 255.0f);
    EXPECT_FLOAT_EQ(scaled_axis_input(-1.0f, -1.0f, 1.0f, 0.0f), -255.0f);
}

TEST(InputScaledAxisInput, GatesBothHalvesAtTheSameDistance) {
    EXPECT_FLOAT_EQ(scaled_axis_input(0.1f, -1.0f, 1.0f, 0.1f), 0.0f);
    EXPECT_FLOAT_EQ(scaled_axis_input(-0.1f, -1.0f, 1.0f, 0.1f), 0.0f);
}

// ---------------------------------------------------------------------------
// ConvertAxis: the half-step
// ---------------------------------------------------------------------------

TEST(InputConvertAxis, TruncatesACentredAxisTo127Not128) {
    // (value + 1) * 127.5 truncates, so a centred axis is 127 while the pad
    // model's resting value is pad::kAnalogCenter (128). Pinned because it is
    // exactly the sort of half-step that gets "corrected" by accident, and doing
    // so changes what a game sees for a stick that has been moved and returned
    // versus one that has never been touched.
    EXPECT_EQ(convert_axis(0.0f), 127u);
    EXPECT_EQ(convert_axis(-1.0f), 0u);
    EXPECT_EQ(convert_axis(1.0f), 255u);
}

TEST(InputClamp, HoldsEachRangeAndTruncates) {
    EXPECT_EQ(clamp_0_to_255(-1.0f), 0u);
    EXPECT_EQ(clamp_0_to_255(254.9f), 254u);
    EXPECT_EQ(clamp_0_to_255(300.0f), 255u);
    EXPECT_EQ(clamp_0_to_1023(-1.0f), 0u);
    EXPECT_EQ(clamp_0_to_1023(1022.9f), 1022u);
    EXPECT_EQ(clamp_0_to_1023(5000.0f), 1023u);
}

// ---------------------------------------------------------------------------
// MultipliedInput: a percentage, not a multiplier
// ---------------------------------------------------------------------------

TEST(InputMultipliedInput, IsAPercentageNotAMultiplier) {
    // 100 is the identity, which is why the reference's own default is 100 and
    // not 1.
    EXPECT_EQ(multiplied_input(200, 100), 200);
    EXPECT_EQ(multiplied_input(200, 50), 100);
    EXPECT_EQ(multiplied_input(200, 150), 300);
    // Integer division, so it truncates.
    EXPECT_EQ(multiplied_input(201, 50), 100);
}

// ---------------------------------------------------------------------------
// NormalizeStickInput / NormalizeTriggerInput / NormalizeDirectedInput
// ---------------------------------------------------------------------------

TEST(InputNormalizeStickInput, ThresholdIsZeroAndFullTravelIsFullRange) {
    EXPECT_EQ(normalize_stick_input(30, 30), 0u);
    EXPECT_EQ(normalize_stick_input(255, 30), 255u);
    EXPECT_EQ(normalize_stick_input(255, 0), 255u);
}

TEST(InputNormalizeStickInput, IgnoreThresholdDropsTheGate) {
    EXPECT_EQ(normalize_stick_input(10, 30, 100, true), 10u);
    EXPECT_EQ(normalize_stick_input(10, 30, 100, false), 0u);
}

TEST(InputNormalizeTriggerInput, IsSilentAtOrBelowTheThreshold) {
    EXPECT_EQ(normalize_trigger_input(0, 0), 0u);
    EXPECT_EQ(normalize_trigger_input(9, 10), 0u);
    EXPECT_EQ(normalize_trigger_input(10, 10), 0u);
}

TEST(InputNormalizeTriggerInput, AThresholdAtTheMaximumSilencesItEntirely) {
    // A different rule from scaled_input's deadzone: here the check runs first, so
    // a threshold at the top of the travel never produces a press at all.
    EXPECT_EQ(normalize_trigger_input(255, 255), 0u);
}

TEST(InputNormalizeTriggerInput, FullTravelStillReachesFullRange) {
    EXPECT_EQ(normalize_trigger_input(255, 0), 255u);
    EXPECT_EQ(normalize_trigger_input(255, 30), 255u);
}

TEST(InputNormalizeDirectedInput, RefusesNegativesAndDegenerateRanges) {
    EXPECT_EQ(normalize_directed_input(-1, 0, 255), 0u);
    EXPECT_EQ(normalize_directed_input(100, 255, 255), 0u);
    EXPECT_EQ(normalize_directed_input(100, 0, 0), 0u);
    EXPECT_EQ(normalize_directed_input(255, 0, 255), 255u);
}

// ---------------------------------------------------------------------------
// NormalizeStickDeadzone: radial, so the gate is a circle
// ---------------------------------------------------------------------------

TEST(InputStickDeadzone, CentredStaysAtTheConvertedCentre) {
    const auto [x, y] = normalize_stick_deadzone(0, 0, 0, 0);
    EXPECT_EQ(x, 127u);
    EXPECT_EQ(y, 127u);
}

TEST(InputStickDeadzone, KeepsADiagonalPointOnItsDiagonal) {
    // Both components are scaled by the same factor, so a diagonal stays
    // diagonal. Per-axis gating would have turned this into a square gate and
    // put the corner outside the deadzone.
    const auto [x, y] = normalize_stick_deadzone(128, 128, 30, 0);
    EXPECT_EQ(x, y);
    EXPECT_GT(x, 127u);
}

TEST(InputStickDeadzone, AnAntiDeadzoneAddsGainInsideTheGate) {
    // Without one, a small deflection is scaled to nothing. With one, the centre
    // is stiff rather than dead.
    const auto [flat, flat_y] = normalize_stick_deadzone(4, 0, 30, 0);
    EXPECT_EQ(flat, 127u);
    EXPECT_EQ(flat_y, 127u);

    const auto [lifted, lifted_y] = normalize_stick_deadzone(4, 0, 30, 40);
    EXPECT_GT(lifted, flat);
    EXPECT_EQ(lifted_y, 127u);
}

TEST(InputStickDeadzone, AFullDeadzoneDoesNotDivideByZero) {
    // deadzone == thumb_max would make `1 - dz` zero, but that branch needs
    // mag > dz, and mag is clamped to 1, so it cannot be taken. Worth pinning
    // because it looks like a hazard and the reason it is not is not obvious.
    const auto [x, y] = normalize_stick_deadzone(255, 255, 255, 0);
    EXPECT_EQ(x, 127u);
    EXPECT_EQ(y, 127u);
}

// ---------------------------------------------------------------------------
// ConvertToSquirclePoint
// ---------------------------------------------------------------------------

TEST(InputSquircle, FactorZeroIsANoOp) {
    u16 x = 150;
    u16 y = 90;
    convert_to_squircle_point(x, y, 0);
    EXPECT_EQ(x, 150u);
    EXPECT_EQ(y, 90u);
}

TEST(InputSquircle, LeavesTheAxesAloneAndBulgesTheDiagonal) {
    // sin(2*angle) is zero along an axis and maximal at 45 degrees, so the shape
    // gains nothing on an axis and the most on the diagonal. That asymmetry is
    // what makes it a squircle rather than just a scale.
    //
    // The axes in this frame run through (255, 127.5) out from the centre, not
    // through the corner of the u16 range, so an interior point on that ray is
    // the thing to compare against.
    u16 ax = 200;
    u16 ay = 128;
    convert_to_squircle_point(ax, ay, 500);
    EXPECT_EQ(ax, 200u);
    EXPECT_EQ(ay, 128u);

    u16 dx = 150;
    u16 dy = 150;
    convert_to_squircle_point(dx, dy, 500);
    EXPECT_GT(dx, 150u);
    EXPECT_EQ(dx, dy);
}

// ---------------------------------------------------------------------------
// Motion: the reference's own unit relations, inverted
// ---------------------------------------------------------------------------

TEST(InputMotion, AccelUsesTheReferenceOneG) {
    // set_raw_orientation reads accel as (raw - 512) / 113, so +1G is 625 and
    // -1G is 399 -- which is exactly the resting Y value of a DS3 lying flat.
    EXPECT_EQ(accel_g_to_raw(1.0f), 625u);
    EXPECT_EQ(accel_g_to_raw(-1.0f), 399u);
    EXPECT_EQ(accel_g_to_raw(-1.0f), pad::kDefaultMotionY);
    EXPECT_EQ(accel_g_to_raw(0.0f), pad::kDefaultMotionX);
    EXPECT_FLOAT_EQ(accel_raw_to_g(399), -1.0f);
    EXPECT_FLOAT_EQ(accel_raw_to_g(625), 1.0f);
}

TEST(InputMotion, GyroUsesTheReferenceFactor) {
    // (raw - 512) / (123/90): 90 degrees per second spans 123 counts.
    EXPECT_EQ(gyro_deg_s_to_raw(90.0f), 635u);
    EXPECT_NEAR(gyro_raw_to_deg_s(635), 90.0f, 1e-3f);
}

TEST(InputMotion, RoundTripsToWithinOneCount) {
    // The forward direction truncates, so the round trip is not exact for a
    // physical value that lands between two counts -- half a g lands on 568.5
    // and comes back as 0.4956. One count is the honest bound, and asserting
    // exactness here would be asserting a rounding that does not happen.
    constexpr f32 kOneCountInG = 1.0f / static_cast<f32>(pad::kMotionOneG);
    for (const f32 g : {-4.0f, -1.0f, 0.0f, 0.5f, 3.0f}) {
        EXPECT_NEAR(accel_raw_to_g(accel_g_to_raw(g)), g, kOneCountInG);
    }

    constexpr f32 kOneCountInDegS = 90.0f / 123.0f;
    for (const f32 d : {-300.0f, -90.0f, 0.0f, 45.0f, 300.0f}) {
        EXPECT_NEAR(gyro_raw_to_deg_s(gyro_deg_s_to_raw(d)), d, kOneCountInDegS);
    }
}

TEST(InputMotion, ClampsToTheSlotRange) {
    EXPECT_EQ(accel_g_to_raw(100.0f), kMotionMax);
    EXPECT_EQ(accel_g_to_raw(-100.0f), 0u);
    EXPECT_EQ(gyro_deg_s_to_raw(10000.0f), kMotionMax);
}

} // namespace
} // namespace cellforge::input
