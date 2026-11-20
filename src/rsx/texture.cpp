#include "texture.h"
#include "render_state.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace cellforge::rsx {

using s32 = std::int32_t;

namespace {

constexpr u32 kTextureFormatMask = ~(kTextureFormatLinear | kTextureFormatUnnormalized);

TextureWrapMode decode_wrap_mode(u32 value)
{
	switch (value & 0xfu)
	{
	case 1: return TextureWrapMode::wrap;
	case 2: return TextureWrapMode::mirror;
	case 3: return TextureWrapMode::clamp_to_edge;
	case 4: return TextureWrapMode::border;
	case 5: return TextureWrapMode::clamp;
	case 6: return TextureWrapMode::mirror_once_clamp_to_edge;
	case 7: return TextureWrapMode::mirror_once_border;
	case 8: return TextureWrapMode::mirror_once_clamp;
	default: return TextureWrapMode::unknown;
	}
}

TextureFilter decode_min_filter(u32 value)
{
	switch (value & 0x7u)
	{
	case 1: return TextureFilter::nearest;
	case 2: return TextureFilter::linear;
	case 3: return TextureFilter::nearest;
	case 4: return TextureFilter::linear;
	case 5: return TextureFilter::nearest;
	case 6: return TextureFilter::linear;
	case 7: return TextureFilter::linear;
	default: return TextureFilter::nearest;
	}
}

TextureFilter decode_mag_filter(u32 value)
{
	switch (value & 0x7u)
	{
	case 1: return TextureFilter::nearest;
	case 2: return TextureFilter::linear;
	case 4: return TextureFilter::linear;
	default: return TextureFilter::nearest;
	}
}

float decode_bias(u32 value)
{
	s32 raw = static_cast<s32>(value & 0x1fffu);
	if ((raw & 0x1000) != 0)
	{
		raw -= 0x2000;
	}
	return static_cast<float>(raw) / 256.f;
}

std::array<u8, 4> decode_remap_channels(u32 control)
{
	return {
		static_cast<u8>(control & 0x3u),
		static_cast<u8>((control >> 2) & 0x3u),
		static_cast<u8>((control >> 4) & 0x3u),
		static_cast<u8>((control >> 6) & 0x3u),
	};
}

std::array<u8, 4> decode_remap_controls(u32 control)
{
	return {
		static_cast<u8>((control >> 8) & 0x3u),
		static_cast<u8>((control >> 10) & 0x3u),
		static_cast<u8>((control >> 12) & 0x3u),
		static_cast<u8>((control >> 14) & 0x3u),
	};
}

std::array<float, 4> decode_border_color(u32 value)
{
	return {
		static_cast<float>((value >> 16) & 0xffu) / 255.f,
		static_cast<float>((value >> 8) & 0xffu) / 255.f,
		static_cast<float>(value & 0xffu) / 255.f,
		static_cast<float>((value >> 24) & 0xffu) / 255.f,
	};
}

std::array<float, 4> to_float(const std::array<u8, 4>& color)
{
	return {
		static_cast<float>(color[0]) / 255.f,
		static_cast<float>(color[1]) / 255.f,
		static_cast<float>(color[2]) / 255.f,
		static_cast<float>(color[3]) / 255.f,
	};
}

std::array<float, 4> apply_remap(const std::array<float, 4>& rgba, const TextureSamplerState& sampler)
{
	const std::array<float, 4> input = {rgba[3], rgba[0], rgba[1], rgba[2]};
	std::array<float, 4> output{};
	for (u32 channel = 0; channel < 4; ++channel)
	{
		switch (sampler.control_map[channel])
		{
		case 0: output[channel] = 0.f; break;
		case 1: output[channel] = 1.f; break;
		default: output[channel] = input[sampler.channel_map[channel] & 3u]; break;
		}
	}
	return {output[1], output[2], output[3], output[0]};
}

std::optional<u32> wrap_index(s32 index, u32 size, TextureWrapMode mode)
{
	if (size == 0)
	{
		return std::nullopt;
	}

	const s32 limit = static_cast<s32>(size);
	switch (mode)
	{
	case TextureWrapMode::wrap:
	{
		index %= limit;
		if (index < 0) index += limit;
		return static_cast<u32>(index);
	}
	case TextureWrapMode::mirror:
	{
		const s32 period = limit * 2;
		index %= period;
		if (index < 0) index += period;
		if (index >= limit) index = period - 1 - index;
		return static_cast<u32>(index);
	}
	case TextureWrapMode::clamp_to_edge:
	case TextureWrapMode::clamp:
	case TextureWrapMode::unknown:
		return static_cast<u32>(std::clamp(index, 0, limit - 1));
	case TextureWrapMode::border:
		if (index < 0 || index >= limit)
		{
			return std::nullopt;
		}
		return static_cast<u32>(index);
	case TextureWrapMode::mirror_once_clamp_to_edge:
	case TextureWrapMode::mirror_once_clamp:
		if (index < 0)
		{
			index = index >= -limit ? -index - 1 : 0;
		}
		else if (index >= limit)
		{
			index = index < limit * 2 ? limit * 2 - 1 - index : limit - 1;
		}
		return static_cast<u32>(index);
	case TextureWrapMode::mirror_once_border:
		if (index < 0)
		{
			if (index < -limit) return std::nullopt;
			index = -index - 1;
		}
		else if (index >= limit)
		{
			if (index >= limit * 2) return std::nullopt;
			index = limit * 2 - 1 - index;
		}
		return static_cast<u32>(index);
	}
	return std::nullopt;
}

bool sample_texel(const UploadedTexture& texture, const TextureSamplerState& sampler, s32 x, s32 y,
                  std::array<float, 4>& out)
{
	const auto wrapped_x = wrap_index(x, texture.width, sampler.wrap_s);
	const auto wrapped_y = wrap_index(y, texture.height, sampler.wrap_t);
	if (!wrapped_x || !wrapped_y)
	{
		return false;
	}
	out = to_float(texture.at(*wrapped_x, *wrapped_y));
	return true;
}

bool deswizzle_a8r8g8b8(const std::vector<u8>& source, std::vector<u8>& destination, u32 width, u32 height,
                        u32 pitch, std::string& error)
{
	if (!std::has_single_bit(width) || !std::has_single_bit(height))
	{
		error = "swizzled texture dimensions must be powers of two";
		return false;
	}
	if (width > 32768 || height > 32768 || pitch < width * 4u)
	{
		error = "unsupported swizzled texture geometry";
		return false;
	}

	const u32 log2width = static_cast<u32>(std::countr_zero(width));
	const u32 log2height = static_cast<u32>(std::countr_zero(height));
	const u32 pitch_in_blocks = pitch / 4u;
	if (static_cast<u64>(pitch_in_blocks) * height * 4ull > source.size())
	{
		error = "swizzled texture data is truncated";
		return false;
	}
	if (static_cast<u64>(width) * height * 4ull > destination.size())
	{
		error = "linear texture data is truncated";
		return false;
	}

	u32 x_mask = 0x55555555u;
	u32 y_mask = 0xAAAAAAAAu;
	u32 limit_mask = std::min(log2width, log2height);
	limit_mask = 1u << (limit_mask << 1);
	x_mask |= ~(limit_mask - 1u);
	y_mask &= limit_mask - 1u;

	u32 offs_y = 0;
	u32 offs_x = 0;
	u32 offs_x0 = 0;
	const u32 y_incr = limit_mask;

	for (u32 y = 0; y < height; ++y)
	{
		const u32 row_offset = y * pitch_in_blocks;
		offs_x = offs_x0;
		for (u32 x = 0; x < width; ++x)
		{
			const u32 source_index = offs_y + offs_x;
			const u32 destination_index = row_offset + x;
			if (static_cast<u64>(source_index + 1u) * 4ull > source.size() ||
			    static_cast<u64>(destination_index + 1u) * 4ull > destination.size())
			{
				error = "swizzled texture index is out of range";
				return false;
			}
			std::memcpy(destination.data() + static_cast<size_t>(destination_index) * 4u,
			            source.data() + static_cast<size_t>(source_index) * 4u, 4);
			offs_x = (offs_x - x_mask) & x_mask;
		}
		offs_y = (offs_y - y_mask) & y_mask;
		if (offs_y == 0)
		{
			offs_x0 += y_incr;
		}
	}

	return true;
}

} // namespace

TextureFormatInfo decode_texture_format(u32 format_code)
{
	switch (format_code & kTextureFormatMask)
	{
	case 0x81: return {TextureBaseFormat::b8, "B8", 1, false};
	case 0x82: return {TextureBaseFormat::a1r5g5b5, "A1R5G5B5", 2, false};
	case 0x83: return {TextureBaseFormat::a4r4g4b4, "A4R4G4B4", 2, false};
	case 0x84: return {TextureBaseFormat::r5g6b5, "R5G6B5", 2, false};
	case 0x85: return {TextureBaseFormat::a8r8g8b8, "A8R8G8B8", 4, false};
	case 0x86: return {TextureBaseFormat::dxt1, "COMPRESSED_DXT1", 0, true};
	case 0x87: return {TextureBaseFormat::dxt23, "COMPRESSED_DXT23", 0, true};
	case 0x88: return {TextureBaseFormat::dxt45, "COMPRESSED_DXT45", 0, true};
	case 0x8b: return {TextureBaseFormat::g8b8, "G8B8", 2, false};
	case 0x8d: return {TextureBaseFormat::compressed_b8r8_g8r8, "COMPRESSED_B8R8_G8R8", 0, true};
	case 0x8e: return {TextureBaseFormat::compressed_r8b8_r8g8, "COMPRESSED_R8B8_R8G8", 0, true};
	case 0x8f: return {TextureBaseFormat::r6g5b5, "R6G5B5", 2, false};
	case 0x90: return {TextureBaseFormat::depth24_d8, "DEPTH24_D8", 4, false};
	case 0x91: return {TextureBaseFormat::depth24_d8_float, "DEPTH24_D8_FLOAT", 4, false};
	case 0x92: return {TextureBaseFormat::depth16, "DEPTH16", 2, false};
	case 0x93: return {TextureBaseFormat::depth16_float, "DEPTH16_FLOAT", 2, false};
	case 0x97: return {TextureBaseFormat::r5g5b5a1, "R5G5B5A1", 2, false};
	default: return {};
	}
}

const char* texture_format_name(u32 format_code)
{
	return decode_texture_format(format_code).name;
}

const char* texture_location_name(u32 location_code)
{
	switch (location_code)
	{
	case 1: return "local";
	case 2: return "main";
	default: return "unknown";
	}
}

TextureSamplerState decode_texture_sampler(const TextureUnitState& unit)
{
	TextureSamplerState sampler;
	if (unit.address_seen)
	{
		sampler.wrap_s = decode_wrap_mode(unit.address);
		sampler.wrap_t = decode_wrap_mode(unit.address >> 8);
		sampler.wrap_r = decode_wrap_mode(unit.address >> 16);
	}
	if (unit.filter_seen)
	{
		sampler.min_filter = decode_min_filter(unit.filter >> 16);
		sampler.mag_filter = decode_mag_filter(unit.filter >> 24);
		sampler.bias = decode_bias(unit.filter);
	}
	if (unit.control1_seen)
	{
		sampler.channel_map = decode_remap_channels(unit.control1);
		sampler.control_map = decode_remap_controls(unit.control1);
	}
	if (unit.border_color_seen)
	{
		sampler.border_color = decode_border_color(unit.border_color);
	}
	return sampler;
}

std::optional<MemoryLocation> TextureDescriptor::memory_location() const
{
	switch (location_code)
	{
	case 1: return MemoryLocation::local;
	case 2: return MemoryLocation::main;
	default: return std::nullopt;
	}
}

std::optional<TextureDescriptor> decode_texture_descriptor(const TextureUnitState& unit)
{
	if (!unit.format_seen || !unit.offset_seen || !unit.image_rect_seen)
	{
		return std::nullopt;
	}

	TextureDescriptor descriptor;
	descriptor.offset = unit.offset;
	descriptor.format_code = unit.format_code();
	descriptor.base_format_code = descriptor.format_code & kTextureFormatMask;
	descriptor.format = decode_texture_format(descriptor.format_code);
	descriptor.location_code = unit.location_code();
	descriptor.cubemap = unit.cubemap();
	descriptor.dimension_code = unit.dimension_code();
	descriptor.mipmap = unit.mipmap();
	descriptor.width = unit.width();
	descriptor.height = unit.height();
	descriptor.pitch = unit.pitch();
	descriptor.depth = unit.depth();
	descriptor.address = unit.address;
	descriptor.filter = unit.filter;
	descriptor.control0 = unit.control0;
	descriptor.control1 = unit.control1;
	descriptor.border_color = unit.border_color;
	descriptor.enabled = unit.enabled();
	return descriptor;
}

TextureUploadResult upload_texture(const TextureDescriptor& descriptor, const AddressContext& context)
{
	TextureUploadResult result;
	if (!descriptor.enabled)
	{
		result.error = "texture is disabled";
		return result;
	}
	const u32 bytes_per_pixel = descriptor.format.bytes_per_pixel;
	const bool is_b8 = descriptor.base_format_code == 0x81 && bytes_per_pixel == 1;
	const bool is_a8r8g8b8 = descriptor.base_format_code == 0x85 && bytes_per_pixel == 4;
	if (!is_b8 && !is_a8r8g8b8)
	{
		result.error = "unsupported texture format";
		return result;
	}
	if (descriptor.dimension_code != 2 || descriptor.cubemap || descriptor.depth > 1)
	{
		result.error = "unsupported texture dimension";
		return result;
	}
	if (descriptor.width == 0 || descriptor.height == 0)
	{
		result.error = "texture has zero dimensions";
		return result;
	}
	if (!context.read_bytes)
	{
		result.error = "texture memory is unavailable";
		return result;
	}

	const u32 row_bytes = descriptor.width * bytes_per_pixel;
	const u32 pitch = descriptor.pitch != 0 ? descriptor.pitch : row_bytes;
	if (pitch < row_bytes)
	{
		result.error = "texture pitch is smaller than its row";
		return result;
	}

	const u64 source_size64 = static_cast<u64>(pitch) * descriptor.height;
	const u64 linear_size64 = static_cast<u64>(row_bytes) * descriptor.height;
	if (source_size64 > std::numeric_limits<u32>::max() || linear_size64 > std::numeric_limits<u32>::max())
	{
		result.error = "texture is too large";
		return result;
	}

	const auto location = descriptor.memory_location();
	if (!location)
	{
		result.error = "texture location is unsupported";
		return result;
	}

	const u32 source_size = static_cast<u32>(source_size64);
	const auto address = resolve_address(descriptor.offset, *location, source_size, context);
	if (!address)
	{
		result.error = "texture address is not mapped";
		return result;
	}

	std::vector<u8> source(source_size);
	if (!context.read_bytes(*address, source_size, source.data()))
	{
		result.error = "texture memory could not be read";
		return result;
	}

	const u32 linear_size = static_cast<u32>(linear_size64);
	std::vector<u8> linear(linear_size);
	if (descriptor.linear())
	{
		for (u32 y = 0; y < descriptor.height; ++y)
		{
			std::memcpy(linear.data() + static_cast<size_t>(y) * row_bytes,
			            source.data() + static_cast<size_t>(y) * pitch, row_bytes);
		}
	}
	else if (!is_a8r8g8b8)
	{
		result.error = "unsupported texture swizzle for this format";
		return result;
	}
	else if (!deswizzle_a8r8g8b8(source, linear, descriptor.width, descriptor.height, pitch, result.error))
	{
		return result;
	}

	result.texture.width = descriptor.width;
	result.texture.height = descriptor.height;
	result.texture.pixels.resize(static_cast<size_t>(descriptor.width) * descriptor.height);
	for (u32 y = 0; y < descriptor.height; ++y)
	{
		for (u32 x = 0; x < descriptor.width; ++x)
		{
			const u8* pixel =
			    linear.data() + (static_cast<size_t>(y) * descriptor.width + x) * bytes_per_pixel;
			std::array<u8, 4>& texel = result.texture.pixels[static_cast<size_t>(y) * descriptor.width + x];
			if (is_b8)
			{
				// RPCS3's B8 swizzle is expressed in ARGB order: {ONE, RED,
				// RED, RED}, so the luminance byte feeds R/G/B and alpha is 1.
				texel = {pixel[0], pixel[0], pixel[0], 255};
			}
			else
			{
				texel = {pixel[1], pixel[2], pixel[3], pixel[0]};
			}
		}
	}

	result.valid = true;
	return result;
}

std::array<float, 4> sample_texture(const UploadedTexture& texture, const TextureSamplerState& sampler,
                                    float u, float v)
{
	if (texture.width == 0 || texture.height == 0)
	{
		return {};
	}

	if (sampler.mag_filter == TextureFilter::nearest)
	{
		std::array<float, 4> texel{};
		if (!sample_texel(texture, sampler, static_cast<s32>(std::floor(u * texture.width)),
		                  static_cast<s32>(std::floor(v * texture.height)), texel))
		{
			return apply_remap(sampler.border_color, sampler);
		}
		return apply_remap(texel, sampler);
	}

	const float x = u * texture.width - 0.5f;
	const float y = v * texture.height - 0.5f;
	const s32 x0 = static_cast<s32>(std::floor(x));
	const s32 y0 = static_cast<s32>(std::floor(y));
	const float fx = x - static_cast<float>(x0);
	const float fy = y - static_cast<float>(y0);

	std::array<float, 4> c00{};
	std::array<float, 4> c10{};
	std::array<float, 4> c01{};
	std::array<float, 4> c11{};
	if (!sample_texel(texture, sampler, x0, y0, c00) ||
	    !sample_texel(texture, sampler, x0 + 1, y0, c10) ||
	    !sample_texel(texture, sampler, x0, y0 + 1, c01) ||
	    !sample_texel(texture, sampler, x0 + 1, y0 + 1, c11))
	{
		return apply_remap(sampler.border_color, sampler);
	}

	std::array<float, 4> color{};
	for (u32 channel = 0; channel < 4; ++channel)
	{
		const float top = c00[channel] + (c10[channel] - c00[channel]) * fx;
		const float bottom = c01[channel] + (c11[channel] - c01[channel]) * fx;
		color[channel] = top + (bottom - top) * fy;
	}
	return apply_remap(color, sampler);
}

} // namespace cellforge::rsx
