#pragma once

#include "rsx_address.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace cellforge::rsx {

struct TextureUnitState;

inline constexpr u32 kTextureFormatLinear = 0x20;
inline constexpr u32 kTextureFormatUnnormalized = 0x40;

enum class TextureBaseFormat : u8
{
	unknown = 0,
	b8,
	a1r5g5b5,
	a4r4g4b4,
	r5g6b5,
	a8r8g8b8,
	dxt1,
	dxt23,
	dxt45,
	g8b8,
	compressed_b8r8_g8r8,
	compressed_r8b8_r8g8,
	r6g5b5,
	depth24_d8,
	depth24_d8_float,
	depth16,
	depth16_float,
	r5g5b5a1,
};

struct TextureFormatInfo
{
	TextureBaseFormat format = TextureBaseFormat::unknown;
	const char* name = "unknown";
	u32 bytes_per_pixel = 0;
	bool compressed = false;
};

TextureFormatInfo decode_texture_format(u32 format_code);
const char* texture_format_name(u32 format_code);
const char* texture_location_name(u32 location_code);

enum class TextureWrapMode : u8
{
	wrap,
	mirror,
	clamp_to_edge,
	border,
	clamp,
	mirror_once_clamp_to_edge,
	mirror_once_border,
	mirror_once_clamp,
	unknown,
};

enum class TextureFilter : u8
{
	nearest,
	linear,
};

struct TextureSamplerState
{
	TextureWrapMode wrap_s = TextureWrapMode::wrap;
	TextureWrapMode wrap_t = TextureWrapMode::wrap;
	TextureWrapMode wrap_r = TextureWrapMode::wrap;
	TextureFilter min_filter = TextureFilter::nearest;
	TextureFilter mag_filter = TextureFilter::nearest;
	float bias = 0.f;
	std::array<u8, 4> channel_map{0, 1, 2, 3};
	std::array<u8, 4> control_map{2, 2, 2, 2};
	std::array<float, 4> border_color{};
};

TextureSamplerState decode_texture_sampler(const TextureUnitState& unit);

struct TextureDescriptor
{
	u32 offset = 0;
	u32 format_code = 0;
	u32 base_format_code = 0;
	TextureFormatInfo format{};
	u32 location_code = 0;
	bool cubemap = false;
	u32 dimension_code = 0;
	u32 mipmap = 0;
	u32 width = 0;
	u32 height = 0;
	u32 pitch = 0;
	u32 depth = 0;
	u32 address = 0;
	u32 filter = 0;
	u32 control0 = 0;
	u32 control1 = 0;
	u32 border_color = 0;
	bool enabled = false;

	bool linear() const { return (format_code & kTextureFormatLinear) != 0; }
	bool swizzled() const { return !linear(); }
	bool unnormalized() const { return (format_code & kTextureFormatUnnormalized) != 0; }
	std::optional<MemoryLocation> memory_location() const;
};

std::optional<TextureDescriptor> decode_texture_descriptor(const TextureUnitState& unit);

struct UploadedTexture
{
	u32 width = 0;
	u32 height = 0;
	std::vector<std::array<u8, 4>> pixels;

	const std::array<u8, 4>& at(u32 x, u32 y) const { return pixels[static_cast<size_t>(y) * width + x]; }
};

struct TextureUploadResult
{
	bool valid = false;
	std::string error;
	UploadedTexture texture;
};

TextureUploadResult upload_texture(const TextureDescriptor& descriptor, const AddressContext& context);
std::array<float, 4> sample_texture(const UploadedTexture& texture, const TextureSamplerState& sampler,
                                    float u, float v);

} // namespace cellforge::rsx
