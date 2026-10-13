#include "vertex_unpack.h"

#include <cstring>

namespace cellforge::rsx {

namespace {

// Sign-extend the low 16 bits to a 32-bit signed value. This is the reference's
// `sext(int bits)` (`RSXVertexFetch.glsl`).
s32 sext16(u32 v)
{
	return static_cast<s32>(static_cast<s16>(v & 0xFFFFu));
}

float bits_to_float(u32 bits)
{
	float f = 0.0f;
	std::memcpy(&f, &bits, sizeof(f));
	return f;
}

// IEEE-754 binary16 -> binary32. Values used by vertex data are ordinary, so the
// subnormal path only needs to be correct, not fast.
float half_to_float(u16 h)
{
	const u32 sign = static_cast<u32>(h >> 15) & 1u;
	const u32 exp = static_cast<u32>(h >> 10) & 0x1Fu;
	const u32 mant = static_cast<u32>(h) & 0x3FFu;

	u32 bits;
	if (exp == 0)
	{
		if (mant == 0)
		{
			bits = sign << 31;
		}
		else
		{
			// Subnormal: shift the mantissa up until it reaches the implicit
			// leading 1, decrementing the exponent to match.
			int e = -1;
			u32 m = mant;
			do
			{
				m <<= 1;
				++e;
			} while ((m & 0x400u) == 0);
			bits = (sign << 31) | (static_cast<u32>(127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
		}
	}
	else if (exp == 0x1Fu)
	{
		bits = (sign << 31) | 0x7F800000u | (mant << 13);
	}
	else
	{
		bits = (sign << 31) | ((exp - 15u + 127u) << 23) | (mant << 13);
	}
	return bits_to_float(bits);
}

// Per-type divisor (`scaling_table` in the reference). The "unscaled" types use
// 1.
float scale_of(VertexBaseType type)
{
	switch (type)
	{
	case VertexBaseType::snorm16:
		return 32767.5f;
	case VertexBaseType::unorm8:
		return 255.0f;
	case VertexBaseType::cmp32:
		return 32767.0f;
	default:
		return 1.0f;
	}
}

// One component, before the final divide by `scale_of(type)`.
float decode_component(VertexBaseType type, u32 raw)
{
	switch (type)
	{
	case VertexBaseType::snorm16:
		return static_cast<float>(sext16(raw)) + 0.5f;
	case VertexBaseType::sint16:
		return static_cast<float>(sext16(raw));
	case VertexBaseType::float32:
		return bits_to_float(raw);
	case VertexBaseType::float16:
		return half_to_float(static_cast<u16>(raw & 0xFFFFu));
	case VertexBaseType::unorm8:
	case VertexBaseType::uint8:
		return static_cast<float>(raw & 0xFFu);
	default:
		return 0.0f;
	}
}

} // namespace

std::optional<UnpackedAttribute> unpack_vertex_attribute(const FetchedAttribute& raw, VertexBaseType type, u32 size)
{
	if (size < 1 || size > 4 || type == VertexBaseType::undefined)
	{
		return std::nullopt;
	}

	UnpackedAttribute out;

	// cmp is a single packed word that always yields four components, so `size`
	// does not partition it the way it does the plain types.
	if (type == VertexBaseType::cmp32)
	{
		const u32 word = raw.raw[0];
		const u32 x = (word >> 0) & 0x7FFu;  // 11 bits
		const u32 y = (word >> 11) & 0x7FFu; // 11 bits
		const u32 z = (word >> 22) & 0x3FFu; // 10 bits
		// Shift each field back to the top of a 16-bit lane so sext16 sees the
		// field's own sign bit, exactly as `sext(result << ivec4(5, 5, 6, 0))`.
		const float scale = scale_of(type);
		out.value[0] = static_cast<float>(sext16(x << 5)) / scale;
		out.value[1] = static_cast<float>(sext16(y << 5)) / scale;
		out.value[2] = static_cast<float>(sext16(z << 6)) / scale;
		out.value[3] = 1.0f;
		return out;
	}

	const float scale = scale_of(type);
	for (u32 i = 0; i < size; ++i)
	{
		out.value[i] = decode_component(type, raw.raw[i]) / scale;
	}
	if (size < 4)
	{
		// Missing components stay 0 (already initialised); alpha is 1.
		out.value[3] = 1.0f;
	}

	return out;
}

} // namespace cellforge::rsx
