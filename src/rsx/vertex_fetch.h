#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace cellforge::rsx {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ---------------------------------------------------------------------------
// Vertex attribute layout and fetch.
//
// A draw names vertex ranges; the attributes behind those vertices are
// described by register writes to the NV4097 vertex attribute array and base
// registers. Each attribute has a base type, a component count, and either a
// stride into a memory buffer or a constant held in a register.
//
// The part worth getting exactly right is the byte size table
// (RSXThread.cpp `get_vertex_type_size_on_host`), because it is not uniform:
//
//   * A 3-component attribute is stored as 4 components for every type except
//     32-bit float. `s1`/`s32k` occupy 8 bytes, `sf` 8, `ub` 4 -- the RGB is
//     really an RGBA slot. `f`3 is genuinely 12 bytes.
//
//   * `cmp` (X11G11Z10) is always 4 bytes regardless of component count.
//
//   * `ub256` is only valid with 4 components.
//
// Component *unpacking* to normalized floats is a separate concern and is not
// modelled here; this slice covers layout and raw fetch only.
// ---------------------------------------------------------------------------

// RSX_VERTEX_BASE_TYPE_* (gcm_enums.h), auto-numbered from UNDEFINED = 0.
enum class VertexBaseType : u8
{
	undefined = 0,
	snorm16 = 1,  // "s1":   signed normalized 16-bit
	float32 = 2,  // "f":    32-bit float
	float16 = 3,  // "sf":   half float
	unorm8 = 4,   // "ub":   unsigned byte as 0.f..1.f
	sint16 = 5,   // "s32k": signed 16-bit int
	cmp32 = 6,    // "cmp":  compressed X11G11Z10, alpha always 1.0
	uint8 = 7,    // "ub256": unsigned byte as 0..255
};

// `to_vertex_base_type` (gcm_enums.h): a raw 0 does not mean "undefined", it
// selects the default type, which is uint8.
std::optional<VertexBaseType> to_vertex_base_type(u32 raw);

// Bytes occupied by a `size`-component attribute of `type`. `size` is the
// component count (1..4). Returns nullopt for a combination the hardware
// rejects, mirroring the `throw_exception("Wrong vector size")` paths.
std::optional<u32> vertex_type_size(VertexBaseType type, u32 size);

// Number of components a `size`-component attribute actually stores, which is
// 4 for the padded 3-component cases and `size` otherwise.
u32 stored_component_count(VertexBaseType type, u32 size);

enum class AttributeSource
{
	buffer,          // strided reads from guest memory
	constant_register, // the value lives in an attribute register
};

struct VertexAttribute
{
	u8 index = 0;
	VertexBaseType type = VertexBaseType::undefined;
	// Component count as written by the guest: 1, 2, 3 or 4.
	u8 size = 4;
	AttributeSource source = AttributeSource::buffer;
	// Bytes between consecutive vertices. Ignored for constant attributes.
	u32 stride = 0;
	// Guest data is big-endian; host-native buffers are not.
	bool big_endian = true;
	// Base offset of this attribute within the buffer.
	u32 base_offset = 0;

	// Buffer source.
	const u8* data = nullptr;
	u32 data_size = 0;

	// Constant source: up to four 32-bit words.
	std::array<u32, 4> constant{};
};

struct FetchedAttribute
{
	// Components actually stored, which is 4 for padded 3-component types.
	u32 count = 0;
	// Raw component values, before any unpacking to float.
	std::array<u32, 4> raw{};
	// Bytes the attribute occupied in the source.
	u32 byte_size = 0;
	// Byte offset the fetch read from.
	u32 offset = 0;
};

// Fetches one vertex's worth of `attr`. Returns nullopt when the attribute
// layout is invalid or the read would run past the end of the buffer.
std::optional<FetchedAttribute> fetch_vertex_attribute(const VertexAttribute& attr, u32 vertex_index);

} // namespace cellforge::rsx
