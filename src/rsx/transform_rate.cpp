#include "transform_rate.h"

namespace cellforge::rsx {

TransformRate resolve_transform_rate(u32 frequency, bool modulo_enabled, u32 first_vertex, u32 vertex_count)
{
	// 0 and 1 both mean "every vertex", and the reference handles them in one
	// case arm. 0 is not a divisor of anything; treating it as 1 is the point.
	if (frequency <= 1 || vertex_count == 0)
	{
		return { TransformRateMode::per_vertex, 1 };
	}

	if (!modulo_enabled)
	{
		return { TransformRateMode::division, frequency };
	}

	// A modulo operation is only necessary if the range actually wraps past the
	// period. The reference compares the last index against the frequency.
	//
	// Done in 64 bits: first_vertex + vertex_count can exceed 2^32 for a large
	// draw, and a wrapped sum here would silently turn a wrapping range into a
	// non-wrapping one.
	const std::uint64_t max_index = static_cast<std::uint64_t>(first_vertex) + vertex_count - 1;
	if (max_index >= frequency)
	{
		return { TransformRateMode::modulo, frequency };
	}

	// The range never reaches the period, so the wrap is a no-op and the
	// attribute behaves as if it were per-vertex.
	return { TransformRateMode::per_vertex, 1 };
}

u32 transform_rate_element(u32 vertex, const TransformRate& rate)
{
	switch (rate.mode)
	{
	case TransformRateMode::division:
		return vertex / rate.divisor;
	case TransformRateMode::modulo:
		return vertex % rate.divisor;
	case TransformRateMode::per_vertex:
		break;
	}
	return vertex;
}

u32 transform_rate_element_span(const TransformRate& rate, u32 first_vertex, u32 vertex_count)
{
	if (vertex_count == 0)
	{
		return 0;
	}
	if (rate.per_vertex())
	{
		return vertex_count;
	}

	if (rate.mode == TransformRateMode::modulo)
	{
		// The touched indices wrap past the end of the period, so they are not a
		// contiguous run and the distance from the first to the last says
		// nothing useful. What matters is how many distinct elements there are,
		// which is capped by the period: a range at least a full period long
		// touches every element.
		return vertex_count < rate.divisor ? vertex_count : rate.divisor;
	}

	// Division is monotonic in the vertex index, so the touched elements form a
	// contiguous run and its length is the distance from first to last. Done in
	// 64 bits, since first_vertex + vertex_count can exceed 2^32.
	const std::uint64_t last = static_cast<std::uint64_t>(first_vertex) + vertex_count - 1;
	const std::uint64_t lo = transform_rate_element(first_vertex, rate);
	const std::uint64_t hi = transform_rate_element(static_cast<u32>(last), rate);
	return static_cast<u32>(hi - lo) + 1u;
}

} // namespace cellforge::rsx
