#pragma once

#include <array>
#include <optional>

#include "vertex_fetch.h"

namespace cellforge::rsx {

// ---------------------------------------------------------------------------
// NV4097 SET_VERTEX_DATA* decode.
//
// The guest writes constant vertex attribute values through a family of
// registers rather than one uniform register. Each method has a fixed element
// type, component count, and -- importantly -- a *register count* that can
// exceed the component count, because attributes are register-aligned.
//
// The reference models this as (nv4097.h `set_vertex_data_impl`):
//
//   increment_per_array_index = (register_count * sizeof(type)) / sizeof(u32)
//   attribute_index           = index / increment_per_array_index
//   vertex_subreg             = index % increment_per_array_index
//
// so a register index addresses a (attribute, sub-register) pair. Only
// `data3f` has register_count (4) greater than its component count (3): the
// GPU requires register alignment of 1, 2 or 4, so a 3-float attribute is
// padded out to a 4-register slot and its fourth sub-register carries nothing.
//
// The values arrive little-endian in the register and are converted to
// big-endian layout, byte-reversing within each element's own width.
// ---------------------------------------------------------------------------

enum class VertexDataMethod
{
	data4ub,   // SET_VERTEX_DATA4UB: 4 normalized bytes
	data1f,    // SET_VERTEX_DATA1F
	data2f,    // SET_VERTEX_DATA2F
	data3f,    // SET_VERTEX_DATA3F: 3 floats, padded to a 4-register slot
	data4f,    // SET_VERTEX_DATA4F
	data2s,    // SET_VERTEX_DATA2S: 2 unsigned 16-bit ints
	data4s,    // SET_VERTEX_DATA4S: 4 unsigned 16-bit ints
	scaled4s,  // SET_VERTEX_DATA_SCALED4S: 4 signed 16-bit, normalized
};

struct VertexDataMethodInfo
{
	VertexDataMethod method = VertexDataMethod::data1f;
	// Base type of a single component. Note that the `4ub` method is unorm8
	// (0..1), *not* the separate ub256 integer type.
	VertexBaseType type = VertexBaseType::float32;
	// Components the guest asked for.
	u32 component_count = 0;
	// Register slots the attribute occupies, which is >= component_count.
	u32 register_count = 0;
	// increment_per_array_index: register indices per attribute.
	u32 registers_per_index = 0;
	// Bytes per component.
	u32 element_bytes = 0;
	// Components delivered by a single register write.
	u32 components_per_arg = 0;
	// True when register_count exceeds component_count, i.e. the attribute
	// occupies padding slots.
	bool alignment_padded() const { return register_count > component_count; }
};

std::optional<VertexDataMethodInfo> vertex_data_method_info(VertexDataMethod method);

struct DecodedVertexData
{
	VertexDataMethod method = VertexDataMethod::data1f;
	VertexDataMethodInfo info{};
	// Which attribute this write targets.
	u32 attribute_index = 0;
	// Which sub-register slot within the attribute.
	u32 vertex_subreg = 0;
	// True when this write lands on a padding slot, which carries no data.
	bool is_padding = false;
	// Components delivered by this write.
	u32 components_delivered = 0;
	// Component values in stored big-endian form.
	std::array<u32, 4> components{};
};

// Decodes one SET_VERTEX_DATA* register write. `reg_index` is the register
// index within the method's range; `arg` is the raw value as written.
std::optional<DecodedVertexData> decode_vertex_data_register(VertexDataMethod method, u32 reg_index, u32 arg);

// Byte offsets of the SET_VERTEX_DATA* method ranges. These are the pre-shift
// values from nv4097.h; each range covers all sixteen attributes.
inline constexpr u32 kRegVertexData4Ub = 0x1940u;
inline constexpr u32 kRegVertexData1F = 0x1e40u;
inline constexpr u32 kRegVertexData2F = 0x1880u;
inline constexpr u32 kRegVertexData3F = 0x1500u;
inline constexpr u32 kRegVertexData4F = 0x1c00u;
inline constexpr u32 kRegVertexData2S = 0x1900u;
inline constexpr u32 kRegVertexData4S = 0x1980u;
inline constexpr u32 kRegVertexDataScaled4S = 0x0a80u;

struct VertexDataRegisterRange
{
	VertexDataMethod method = VertexDataMethod::data1f;
	u32 base_register = 0;
	// Number of 32-bit registers the whole attribute range occupies.
	u32 register_count = 0;
};

// Finds the SET_VERTEX_DATA* method whose range contains `reg`.
std::optional<VertexDataRegisterRange> vertex_data_register_range(u32 reg);

// Accumulates the register writes for one vertex attribute. A 3-float
// attribute has a padding slot, so writes are keyed by sub-register and only
// the data-bearing slots are stored.
struct RegisterVertexAttribute
{
	bool present = false;
	VertexDataMethod method = VertexDataMethod::data1f;
	VertexDataMethodInfo info{};
	// Components in the same stored big-endian form as DecodedVertexData.
	std::array<u32, 4> components{};

	void apply(const DecodedVertexData& decoded);
	// Converts the stored components to shader floats. Missing components use
	// the usual (0, 0, 0, 1) defaults.
	std::optional<std::array<float, 4>> as_floats() const;
};

} // namespace cellforge::rsx
