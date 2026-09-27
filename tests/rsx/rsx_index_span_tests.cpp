#include <gtest/gtest.h>

#include <cstddef>
#include <span>
#include <vector>

#include "index_span.h"

namespace cellforge::rsx {
namespace {

// Builds a big-endian index element of `size` bytes, the way the guest wrote it.
void push_be(std::vector<std::byte>& out, u32 value, u32 size)
{
	for (u32 i = size; i-- > 0;)
	{
		out.push_back(static_cast<std::byte>((value >> (i * 8)) & 0xff));
	}
}

std::vector<std::byte> be_indices(std::initializer_list<u32> values, u32 size)
{
	std::vector<std::byte> out;
	for (const u32 v : values)
	{
		push_be(out, v, size);
	}
	return out;
}

IndexScan scan(const std::vector<std::byte>& bytes, IndexArrayType type, u32 count,
               bool restart = false, u32 restart_index = 0)
{
	return scan_index_elements(std::span<const std::byte>(bytes.data(), bytes.size()), type, count, restart,
	                           restart_index);
}

} // namespace

// ---- element decoding -------------------------------------------------------

TEST(IndexSpan, ReadsThirtyTwoBitElementsBigEndian)
{
	const auto bytes = be_indices({ 0x00000001, 0x00000002 }, 4);
	const auto s = scan(bytes, IndexArrayType::u32, 2);

	EXPECT_EQ(s.element_count, 2u);
	EXPECT_EQ(s.min_index, 1u);
	EXPECT_EQ(s.max_index, 2u);
	EXPECT_TRUE(s.has_vertex);
}

TEST(IndexSpan, ReadsSixteenBitElementsBigEndian)
{
	// 0x0102 as big-endian u16 is bytes 01 02, not 02 01.
	const auto bytes = be_indices({ 0x0102 }, 2);
	const auto s = scan(bytes, IndexArrayType::u16, 1);

	EXPECT_EQ(s.min_index, 0x0102u);
	EXPECT_EQ(s.max_index, 0x0102u);
}

TEST(IndexSpan, SixteenBitWidthIsNotConfusedWithThirtyTwo)
{
	const auto bytes = be_indices({ 0xffff }, 2);
	const auto s = scan(bytes, IndexArrayType::u16, 1);
	EXPECT_EQ(s.max_index, 0xffffu);
}

// ---- bounds -----------------------------------------------------------------

TEST(IndexSpan, BoundsCoverEveryElement)
{
	const auto bytes = be_indices({ 5, 3, 9, 1 }, 4);
	const auto s = scan(bytes, IndexArrayType::u32, 4);

	EXPECT_EQ(s.min_index, 1u);
	EXPECT_EQ(s.max_index, 9u);
}

TEST(IndexSpan, SingleElementIsItsOwnMinAndMax)
{
	const auto bytes = be_indices({ 42 }, 4);
	const auto s = scan(bytes, IndexArrayType::u32, 1);

	EXPECT_EQ(s.min_index, 42u);
	EXPECT_EQ(s.max_index, 42u);
}

TEST(IndexSpan, EmptySpanReportsNoVertex)
{
	const auto s = scan({}, IndexArrayType::u32, 4);

	EXPECT_EQ(s.element_count, 0u);
	EXPECT_FALSE(s.has_vertex);
	// The sentinel minimum must not escape as a real index.
	EXPECT_EQ(s.min_index, 0u);
}

TEST(IndexSpan, ZeroCountDoesNotRead)
{
	const auto bytes = be_indices({ 7, 8 }, 4);
	const auto s = scan(bytes, IndexArrayType::u32, 0);

	EXPECT_EQ(s.element_count, 0u);
	EXPECT_FALSE(s.has_vertex);
}

TEST(IndexSpan, SpanShorterThanTheDrawStopsAtTheEnd)
{
	// The draw claims four elements but only two are readable. The scan reports
	// what it actually saw rather than reading past the span.
	const auto bytes = be_indices({ 2, 8 }, 4);
	const auto s = scan(bytes, IndexArrayType::u32, 4);

	EXPECT_EQ(s.element_count, 2u);
	EXPECT_EQ(s.min_index, 2u);
	EXPECT_EQ(s.max_index, 8u);
	EXPECT_TRUE(s.has_vertex);
}

TEST(IndexSpan, ZeroWidthElementTypeReadsNothing)
{
	const auto bytes = be_indices({ 1 }, 4);
	// An out-of-range type has no element size, so nothing can be read.
	const auto s = scan(bytes, static_cast<IndexArrayType>(7), 1);

	EXPECT_EQ(s.element_count, 0u);
	EXPECT_FALSE(s.has_vertex);
}

// ---- primitive restart ------------------------------------------------------

TEST(IndexSpan, RestartMarkerIsNotAVertex)
{
	// A restart marker is a value like any other, so without the flag it would
	// widen the span; with it, the marker is not a vertex at all.
	const auto bytes = be_indices({ 1, 0xffff, 2 }, 4);

	const auto without = scan(bytes, IndexArrayType::u32, 3, false, 0xffff);
	EXPECT_EQ(without.min_index, 1u);
	EXPECT_EQ(without.max_index, 0xffffu);
	EXPECT_FALSE(without.uses_restart);

	const auto with = scan(bytes, IndexArrayType::u32, 3, true, 0xffff);
	EXPECT_EQ(with.min_index, 1u);
	EXPECT_EQ(with.max_index, 2u);
	EXPECT_TRUE(with.uses_restart);
}

TEST(IndexSpan, AllRestartMarkersLeavesNoVertex)
{
	const auto bytes = be_indices({ 0xffff, 0xffff }, 4);
	const auto s = scan(bytes, IndexArrayType::u32, 2, true, 0xffff);

	EXPECT_TRUE(s.uses_restart);
	EXPECT_FALSE(s.has_vertex);
	EXPECT_EQ(s.min_index, 0u);
}

// ---- rebase -----------------------------------------------------------------

TEST(IndexSpan, RebaseYieldsTheSpanAndTheBase)
{
	// RPCS3 VKGSRender::upload_vertex_data: the span is max - min + 1 wide.
	const auto s = scan(be_indices({ 4, 9, 6 }, 4), IndexArrayType::u32, 3);
	const auto range = rebase_index_scan(s, 0, false);

	EXPECT_TRUE(range.valid);
	EXPECT_EQ(range.vertex_count, 6u); // 9 - 4 + 1
	EXPECT_EQ(range.vertex_base, 4u);
	EXPECT_EQ(range.index_base, 4u);
}

TEST(IndexSpan, RebaseFlagMovesOnlyTheBaseTheGpuIsTold)
{
	const auto s = scan(be_indices({ 4, 9 }, 4), IndexArrayType::u32, 2);

	const auto plain = rebase_index_scan(s, 0, false);
	EXPECT_EQ(plain.vertex_base, 4u);
	EXPECT_EQ(plain.vertex_count, 6u);

	const auto rebased = rebase_index_scan(s, 0x10, true);
	EXPECT_EQ(rebased.vertex_base, 0x14u);  // 4 + 0x10
	EXPECT_EQ(rebased.index_base, 4u);      // the raw minimum is kept
	EXPECT_EQ(rebased.vertex_count, 6u);    // measured before the rebase
}

TEST(IndexSpan, IndexBaseOffsetIsTwentyBitsWide)
{
	// get_index_from_base is (index + base) & 0xFFFFF, so a base offset that
	// only sets bit 20 rebases to the same place as no rebase at all, and one
	// that fills all 20 bits carries out of the top.
	const auto s = scan(be_indices({ 4, 9 }, 4), IndexArrayType::u32, 2);

	EXPECT_EQ(rebase_index_scan(s, 0x100000, true).vertex_base, 4u);
	EXPECT_EQ(rebase_index_scan(s, 0x000000, true).vertex_base, 4u);
	EXPECT_EQ(rebase_index_scan(s, 0x000010, true).vertex_base, 0x14u);
	EXPECT_EQ(rebase_index_scan(s, 0x0fffff, true).vertex_base, 3u); // 0x100003 & 0xFFFFF
}

TEST(IndexSpan, RebaseKeepsTheSpanIndependentOfTheBase)
{
	const auto s = scan(be_indices({ 1, 2 }, 4), IndexArrayType::u32, 2);
	const auto plain = rebase_index_scan(s, 0, false);
	const auto rebased = rebase_index_scan(s, 100, true);

	EXPECT_EQ(plain.vertex_count, rebased.vertex_count);
	EXPECT_EQ(plain.vertex_base + 100u, rebased.vertex_base);
}

TEST(IndexSpan, EmptyScanRebasesToNothing)
{
	const auto s = scan({}, IndexArrayType::u32, 4);
	const auto range = rebase_index_scan(s, 0, true);

	EXPECT_FALSE(range.valid);
	EXPECT_EQ(range.vertex_count, 0u);
}

// ---- vertex data window -----------------------------------------------------

TEST(IndexSpan, WindowStartsAtTheRebasedBase)
{
	const auto s = scan(be_indices({ 4, 9 }, 4), IndexArrayType::u32, 2);
	const auto range = rebase_index_scan(s, 0, false);

	const auto window = vertex_data_window(range, 32);
	ASSERT_TRUE(window.has_value());
	EXPECT_EQ(window->first, 4u * 32u);
	EXPECT_EQ(window->size, 6u * 32u);
	EXPECT_TRUE(window->valid);
}

TEST(IndexSpan, WindowFollowsTheRebase)
{
	const auto s = scan(be_indices({ 4, 9 }, 4), IndexArrayType::u32, 2);
	const auto range = rebase_index_scan(s, 10, true);

	const auto window = vertex_data_window(range, 16);
	ASSERT_TRUE(window.has_value());
	EXPECT_EQ(window->first, 14u * 16u);
	EXPECT_EQ(window->size, 6u * 16u);
}

TEST(IndexSpan, ZeroStrideHasNoWindow)
{
	// A constant attribute shares one element across every vertex, so there are
	// no per-vertex bytes to window.
	const auto s = scan(be_indices({ 1, 2 }, 4), IndexArrayType::u32, 2);
	const auto range = rebase_index_scan(s, 0, false);

	EXPECT_FALSE(vertex_data_window(range, 0).has_value());
}

TEST(IndexSpan, InvalidRangeHasNoWindow)
{
	EXPECT_FALSE(vertex_data_window(RebasedIndexRange{}, 32).has_value());
}

TEST(IndexSpan, WindowPastTheAddressSpaceIsRejected)
{
	IndexScan s;
	s.element_count = 1;
	s.min_index = 0xffff0000u;
	s.max_index = 0xffff0000u;
	s.has_vertex = true;

	const auto range = rebase_index_scan(s, 0, false);
	ASSERT_TRUE(range.valid);

	// A 64 KiB span of 64 KiB-strided vertices cannot be expressed in 32 bits.
	EXPECT_FALSE(vertex_data_window(range, 0x10000).has_value());
}

} // namespace cellforge::rsx
