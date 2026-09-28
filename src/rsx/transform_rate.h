#pragma once

#include <cstdint>

namespace cellforge::rsx {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ---------------------------------------------------------------------------
// Transform rate: how many vertices share one attribute value.
//
// An attribute's ARRAY_FORMAT carries a `frequency`. 0 and 1 mean every vertex
// reads its own element. Above 1 the value is a divisor, and what it divides
// depends on the attribute's bit in SET_FREQUENCY_DIVIDER_OPERATION:
//
//   unset  the array is a division: vertex i reads element i / frequency
//   set    the array wraps:       vertex i reads element i % frequency
//
// The modulo case has a condition that is easy to miss, and the reference is
// explicit about why (RSXDrawCommands.cpp):
//
//   "Only set modulo mask if a modulo op is actually necessary! This requires
//    that the uploaded range for this attr = [0, freq-1]. Ignoring modulo op if
//    the rendered range does not wrap allows for range optimization."
//
// In other words a range that never reaches the frequency period does not wrap,
// so the modulo is dropped and the attribute is treated as per-vertex. That is
// an optimisation the hardware performs, not a simplification on our part, so
// reproducing it keeps a short draw from being mistaken for a wrapping one.
//
// The reference packs the result into the attribute descriptor as
// `frequency << 8`, or sets bit 8 for the per-vertex case. `1 << 8` is
// literally named `default_frequency_mask` there. This module returns the
// decision directly instead of the packed word, since nothing here needs the
// descriptor layout.
// ---------------------------------------------------------------------------

enum class TransformRateMode
{
	// Every vertex reads its own element. No divisor.
	per_vertex,
	// vertex / divisor
	division,
	// vertex % divisor
	modulo,
};

struct TransformRate
{
	TransformRateMode mode = TransformRateMode::per_vertex;
	// Vertices per element. Always 1 for per_vertex, and always the frequency
	// otherwise, so 0 is never stored.
	u32 divisor = 1;

	bool per_vertex() const { return mode == TransformRateMode::per_vertex; }
};

// Decides the transform rate for one attribute over one vertex range.
// `frequency` is the raw ARRAY_FORMAT field, `modulo_enabled` the attribute's
// bit in SET_FREQUENCY_DIVIDER_OPERATION, and `first_vertex`/`vertex_count`
// describe the range being drawn.
TransformRate resolve_transform_rate(u32 frequency, bool modulo_enabled, u32 first_vertex, u32 vertex_count);

// Which element of the attribute array vertex `vertex` reads. Out-of-range
// indices are not clamped: a caller asking about a vertex it did not draw gets
// the arithmetic answer, which is what makes the wrap visible.
//
// 64-bit because a vertex index is a full 32-bit number and the last vertex of a
// range can be higher than that: `first_vertex + vertex_count - 1` overflows
// 2^32 for a large range, and dividing the truncated value would alias onto a
// small index.
u64 transform_rate_element(u64 vertex, const TransformRate& rate);

// How many distinct elements a range touches. For per-vertex that is the
// vertex count; for division it is the length of the contiguous run of
// quotients; for modulo it is capped by the period, because the touched indices
// wrap and are not contiguous.
//
// Note that a modulo range's elements are *not* a contiguous run, so a fetcher
// must ask transform_rate_element per vertex rather than read a span. This
// tells it how many distinct values to expect, not where they are.
u32 transform_rate_element_span(const TransformRate& rate, u32 first_vertex, u32 vertex_count);

} // namespace cellforge::rsx
