#pragma once

#include <array>
#include <optional>

#include "vertex_fetch.h"

namespace cellforge::rsx {

using s16 = std::int16_t;
using s32 = std::int32_t;

// ---------------------------------------------------------------------------
// Vertex attribute value conversion.
//
// `fetch_vertex_attribute` returns the raw components as they sit in memory; a
// shader sees them decoded to a `vec4` of floats. On real hardware this happens
// in the vertex fetch unit, and RPCS3 leaves it to the host GPU: it maps the
// attribute to a host format and lets the GPU unpack, or (for the GLSL path)
// emits the decode inline (`RSXVertexFetch.glsl`, `fetch_attribute`). With no
// GPU and no shader backend in this emulator we decode on the CPU instead -- a
// deliberate, documented divergence from "the GPU does it", chosen because it is
// the part that can actually be pinned by a test here. A future renderer would
// upload these as four 32-bit floats; nothing above this layer depends on the
// choice.
//
// The rules below are the reference's, component for component:
//
//   * snorm16 : (sext16(v) + 0.5) / 32767.5   -- the offset keeps the mapping
//               symmetric, so -32768 -> -1.0 and 32767 -> +1.0.
//   * sint16  : sext16(v), unscaled           -- a signed integer attribute.
//   * float32 : bitcast, unscaled.
//   * float16 : half -> float, unscaled.
//   * unorm8  : v / 255, unscaled source byte.
//   * uint8   : v, unscaled                   -- the raw 0..255 byte.
//   * cmp32   : packed X11G11Z10, each field sign-extended after being shifted
//               back up to 16 bits (X/Y by 5, Z by 6) and divided by 32767;
//               W is always 1.
//
// A component the guest did not supply reads 0, except alpha (W), which is 1.
// ---------------------------------------------------------------------------

struct UnpackedAttribute
{
	// Always four components: the RSX hands every attribute to the shader as a
	// vec4, padding short attributes with (0, 0, 0, 1).
	std::array<float, 4> value{};
};

// Decodes `raw` (as produced by `fetch_vertex_attribute`) of `type` and `size`
// components into the float vec4 the shader sees. Returns nullopt when the type
// is undefined or `size` is out of range.
std::optional<UnpackedAttribute> unpack_vertex_attribute(const FetchedAttribute& raw, VertexBaseType type, u32 size);

} // namespace cellforge::rsx
