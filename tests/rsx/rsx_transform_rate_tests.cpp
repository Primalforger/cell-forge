#include <gtest/gtest.h>

#include "transform_rate.h"

using namespace cellforge::rsx;

namespace {

TransformRate rate(u32 frequency, bool modulo, u32 first, u32 count)
{
	return resolve_transform_rate(frequency, modulo, first, count);
}

} // namespace

// ---- frequency 0 and 1 mean per-vertex -------------------------------------

TEST(TransformRateTest, ZeroFrequencyIsPerVertex)
{
	// 0 is not a divisor of anything; it is the same as 1.
	const auto r = rate(0, false, 0, 8);
	EXPECT_EQ(r.mode, TransformRateMode::per_vertex);
	EXPECT_EQ(r.divisor, 1u);
}

TEST(TransformRateTest, OneIsPerVertex)
{
	EXPECT_EQ(rate(1, false, 0, 8).mode, TransformRateMode::per_vertex);
	EXPECT_EQ(rate(1, true, 0, 8).mode, TransformRateMode::per_vertex);
}

TEST(TransformRateTest, EmptyRangeIsPerVertex)
{
	// Nothing is drawn, so no rate is meaningful. The reference never reaches
	// this, but computing one from an empty range would divide by nothing.
	EXPECT_EQ(rate(4, true, 0, 0).mode, TransformRateMode::per_vertex);
}

// ---- division ---------------------------------------------------------------

TEST(TransformRateTest, ModuloUnsetGivesDivision)
{
	const auto r = rate(4, false, 0, 8);
	EXPECT_EQ(r.mode, TransformRateMode::division);
	EXPECT_EQ(r.divisor, 4u);
}

TEST(TransformRateTest, DivisionElementIndices)
{
	const TransformRate r{ TransformRateMode::division, 4 };
	EXPECT_EQ(transform_rate_element(0, r), 0u);
	EXPECT_EQ(transform_rate_element(3, r), 0u);
	EXPECT_EQ(transform_rate_element(4, r), 1u);
	EXPECT_EQ(transform_rate_element(7, r), 1u);
	EXPECT_EQ(transform_rate_element(8, r), 2u);
}

// ---- modulo, and the condition for actually needing it ---------------------

TEST(TransformRateTest, ModuloSetAndRangeWrapsGivesModulo)
{
	// Last index 7 reaches past the period of 4, so the wrap is real.
	const auto r = rate(4, true, 0, 8);
	EXPECT_EQ(r.mode, TransformRateMode::modulo);
	EXPECT_EQ(r.divisor, 4u);
}

TEST(TransformRateTest, ModuloSetAndRangeDoesNotWrapFallsBackToPerVertex)
{
	// "Only set modulo mask if a modulo op is actually necessary!" Last index is
	// 3, which never reaches the period, so % 4 is the identity and the
	// attribute is per-vertex. This is the hardware's own optimisation.
	const auto r = rate(4, true, 0, 4);
	EXPECT_EQ(r.mode, TransformRateMode::per_vertex);
	EXPECT_EQ(r.divisor, 1u);
}

TEST(TransformRateTest, WrapBoundaryIsInclusiveOfTheFrequency)
{
	// max_index >= frequency, so 4 vertices starting at 1 reach index 4.
	EXPECT_EQ(rate(4, true, 1, 4).mode, TransformRateMode::modulo);
	// Three vertices from 1 reach index 3, which does not.
	EXPECT_EQ(rate(4, true, 1, 3).mode, TransformRateMode::per_vertex);
}

TEST(TransformRateTest, RangeStartingHighAlwaysWraps)
{
	// Starting past the period means it wraps no matter how short it is.
	EXPECT_EQ(rate(4, true, 10, 2).mode, TransformRateMode::modulo);
}

TEST(TransformRateTest, ModuloElementIndicesWrap)
{
	const TransformRate r{ TransformRateMode::modulo, 4 };
	EXPECT_EQ(transform_rate_element(0, r), 0u);
	EXPECT_EQ(transform_rate_element(3, r), 3u);
	EXPECT_EQ(transform_rate_element(4, r), 0u);
	EXPECT_EQ(transform_rate_element(5, r), 1u);
	EXPECT_EQ(transform_rate_element(9, r), 1u);
}

TEST(TransformRateTest, ModuloAndDivisionPickDifferentElements)
{
	const TransformRate div{ TransformRateMode::division, 4 };
	const TransformRate mod{ TransformRateMode::modulo, 4 };
	// Vertex 6: 6/4 = 1, but 6%4 = 2.
	EXPECT_EQ(transform_rate_element(6, div), 1u);
	EXPECT_EQ(transform_rate_element(6, mod), 2u);
}

// ---- large ranges must not wrap the index arithmetic -----------------------

TEST(TransformRateTest, HugeRangeStillDetectsTheWrap)
{
	// first + count exceeds 2^32. In 32-bit arithmetic the sum wraps to a small
	// number, max_index lands below the frequency, and a genuinely wrapping
	// range would be misreported as per-vertex.
	const auto r = rate(4, true, 0xFFFFF000u, 0x20000u);
	EXPECT_EQ(r.mode, TransformRateMode::modulo);
}

TEST(TransformRateTest, DivisionSpanSurvivesARangeEndingPastThirtyTwoBits)
{
	// The wrap decision is made in 64 bits, but the element index a vertex maps
	// to is a full 32-bit number: a vertex at 0xFFFFFFFF divided by 2 is
	// 0x7FFFFFFF, and the one after it is 0x80000000. Both are representable, so
	// the span is two elements. Folding the vertex index to 32 bits first would
	// put the end of the range below its start and report a span billions wide.
	const auto r = rate(2, false, 0xFFFFFFFFu, 2);
	EXPECT_EQ(transform_rate_element_span(r, 0xFFFFFFFFu, 2), 2u);
}

TEST(TransformRateTest, ElementIndexIsNotTruncatedToThirtyTwoBits)
{
	const auto r = rate(2, false, 0, 2);
	// A 64-bit vertex index divides out in 64 bits, so the element is the high
	// half of the space rather than an alias of a small index.
	EXPECT_EQ(transform_rate_element(0x100000000ull, r), 0x80000000ull);
}

TEST(TransformRateTest, PerVertexElementIsTheVertexItself)
{
	const auto r = rate(0, false, 0, 0);
	EXPECT_EQ(transform_rate_element(0, r), 0u);
	EXPECT_EQ(transform_rate_element(1234, r), 1234u);
}

// ---- element span -----------------------------------------------------------

TEST(TransformRateTest, PerVertexSpanIsTheVertexCount)
{
	EXPECT_EQ(transform_rate_element_span(rate(0, false, 0, 8), 0, 8), 8u);
	EXPECT_EQ(transform_rate_element_span(rate(0, false, 100, 8), 100, 8), 8u);
}

TEST(TransformRateTest, EmptySpanIsZero)
{
	EXPECT_EQ(transform_rate_element_span(rate(0, false, 0, 0), 0, 0), 0u);
}

TEST(TransformRateTest, DivisionSpanCountsTheQuotients)
{
	// Vertices 0..7 at frequency 4 touch elements 0 and 1.
	EXPECT_EQ(transform_rate_element_span(rate(4, false, 0, 8), 0, 8), 2u);
	// Vertices 4..7 all land on element 1.
	EXPECT_EQ(transform_rate_element_span(rate(4, false, 4, 4), 4, 4), 1u);
	// Vertices 2..5 touch elements 0 and 1.
	EXPECT_EQ(transform_rate_element_span(rate(4, false, 2, 4), 2, 4), 2u);
}

TEST(TransformRateTest, ModuloSpanDoesNotUnderflowWhenItWraps)
{
	// Vertices 3 and 4 at frequency 4 touch elements 3, then 0. A naive
	// hi - lo would be 0 - 3 and wrap to a huge number.
	EXPECT_EQ(transform_rate_element_span(TransformRate{ TransformRateMode::modulo, 4 }, 3, 2), 2u);
}

TEST(TransformRateTest, ModuloSpanWhenItDoesNotWrap)
{
	// Vertices 0..3 at frequency 4: elements 0,1,2,3.
	EXPECT_EQ(transform_rate_element_span(TransformRate{ TransformRateMode::modulo, 4 }, 0, 4), 4u);
	// A full period repeated still touches each element once.
	EXPECT_EQ(transform_rate_element_span(TransformRate{ TransformRateMode::modulo, 4 }, 0, 8), 4u);
}

TEST(TransformRateTest, ModuloSpanSpanningSeveralPeriods)
{
	const TransformRate mod{ TransformRateMode::modulo, 4 };
	// Vertices 0..11 at frequency 4 covers the period three times over, but
	// still touches only the four elements.
	EXPECT_EQ(transform_rate_element_span(mod, 0, 12), 4u);
	// Starting at 2 and running 6 gives 2,3,0,1,2,3: all four elements, and
	// notably not a contiguous run, so the count is not the path length.
	EXPECT_EQ(transform_rate_element_span(mod, 2, 6), 4u);
	// A range shorter than the period touches only that many elements.
	EXPECT_EQ(transform_rate_element_span(mod, 2, 3), 3u);
}
