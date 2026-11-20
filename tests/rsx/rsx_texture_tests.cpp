#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <vector>

#include "render_state.h"
#include "texture.h"

using namespace cellforge::rsx;

namespace {

TextureUnitState cube_texture_unit()
{
	TextureUnitState unit;
	unit.offset_seen = true;
	unit.offset = 0x00b50000;
	unit.format_seen = true;
	unit.format = (1u << 16) | (2u << 4) | (1u << 3) | 1u | (0xa5u << 8);
	unit.address_seen = true;
	unit.address = 0x10050505;
	unit.control0_seen = true;
	unit.control0 = 0x80000000;
	unit.filter_seen = true;
	unit.filter = 0x02022000;
	unit.image_rect_seen = true;
	unit.image_rect = (256u << 16) | 256u;
	unit.border_color_seen = true;
	unit.border_color = 0;
	unit.control1_seen = true;
	unit.control1 = 0xaae4;
	unit.control3_seen = true;
	unit.control3 = (1u << 20) | 1024u;
	return unit;
}

TextureDescriptor linear_descriptor(u32 offset, u32 width, u32 height, u32 pitch)
{
	TextureDescriptor descriptor;
	descriptor.enabled = true;
	descriptor.offset = offset;
	descriptor.format_code = 0xa5;
	descriptor.base_format_code = 0x85;
	descriptor.format = decode_texture_format(descriptor.format_code);
	descriptor.location_code = 1;
	descriptor.dimension_code = 2;
	descriptor.width = width;
	descriptor.height = height;
	descriptor.pitch = pitch;
	descriptor.depth = 1;
	return descriptor;
}

TextureDescriptor swizzled_descriptor(u32 offset, u32 width, u32 height, u32 pitch)
{
	TextureDescriptor descriptor = linear_descriptor(offset, width, height, pitch);
	descriptor.format_code = 0x85;
	descriptor.format = decode_texture_format(descriptor.format_code);
	return descriptor;
}

AddressContext local_context(const std::vector<u8>& bytes)
{
	AddressContext context;
	context.local_mem_size = static_cast<u32>(bytes.size());
	context.read_bytes = [&bytes](u32 ea, u32 size, void* out) {
		if (ea < kLocalMemBase)
		{
			return false;
		}
		const u32 offset = ea - kLocalMemBase;
		if (offset > bytes.size() || size > bytes.size() - offset)
		{
			return false;
		}
		std::memcpy(out, bytes.data() + offset, size);
		return true;
	};
	return context;
}

UploadedTexture make_2x2_texture()
{
	UploadedTexture texture;
	texture.width = 2;
	texture.height = 2;
	texture.pixels = {
		{255, 0, 0, 255},
		{0, 255, 0, 255},
		{0, 0, 255, 255},
		{255, 255, 255, 255},
	};
	return texture;
}

} // namespace

TEST(RsxTexture, FormatDecodeIgnoresLinearAndUnnormalizedFlags)
{
	const TextureFormatInfo base = decode_texture_format(0x85);
	const TextureFormatInfo flagged = decode_texture_format(0xa5);

	EXPECT_EQ(base.format, TextureBaseFormat::a8r8g8b8);
	EXPECT_EQ(base.bytes_per_pixel, 4u);
	EXPECT_STREQ(base.name, "A8R8G8B8");
	EXPECT_EQ(flagged.format, TextureBaseFormat::a8r8g8b8);
	EXPECT_STREQ(texture_format_name(0xa5), "A8R8G8B8");

	TextureUnitState unit;
	unit.format = 0xe5u << 8;
	EXPECT_EQ(unit.format_base_code(), 0x85u);
	EXPECT_TRUE(unit.linear());
	EXPECT_TRUE(unit.unnormalized());
}

TEST(RsxTexture, CubeTextureStateDecodesLinearA8R8G8B8)
{
	const TextureUnitState unit = cube_texture_unit();
	const auto descriptor = decode_texture_descriptor(unit);

	ASSERT_TRUE(descriptor.has_value());
	EXPECT_EQ(descriptor->offset, 0x00b50000u);
	EXPECT_EQ(descriptor->format_code, 0xa5u);
	EXPECT_EQ(descriptor->base_format_code, 0x85u);
	EXPECT_EQ(descriptor->format.format, TextureBaseFormat::a8r8g8b8);
	EXPECT_EQ(descriptor->location_code, 1u);
	EXPECT_STREQ(texture_location_name(descriptor->location_code), "local");
	EXPECT_EQ(descriptor->width, 256u);
	EXPECT_EQ(descriptor->height, 256u);
	EXPECT_EQ(descriptor->pitch, 1024u);
	EXPECT_EQ(descriptor->depth, 1u);
	EXPECT_TRUE(descriptor->linear());
	EXPECT_FALSE(descriptor->unnormalized());
	EXPECT_FALSE(descriptor->swizzled());
	EXPECT_TRUE(descriptor->enabled);
	EXPECT_EQ(descriptor->memory_location(), MemoryLocation::local);
}

TEST(RsxTexture, PitchUsesTwentyBitsAndDepthUsesTheUpperBits)
{
	TextureUnitState unit;
	unit.control3 = (1u << 20) | (1u << 16) | 0x400u;

	EXPECT_EQ(unit.pitch(), 0x10400u);
	EXPECT_EQ(unit.depth(), 1u);
}

TEST(RsxTexture, SamplerDecodeUsesClampAndLinearFilters)
{
	const TextureUnitState unit = cube_texture_unit();
	const TextureSamplerState sampler = decode_texture_sampler(unit);

	EXPECT_EQ(sampler.wrap_s, TextureWrapMode::clamp);
	EXPECT_EQ(sampler.wrap_t, TextureWrapMode::clamp);
	EXPECT_EQ(sampler.wrap_r, TextureWrapMode::clamp);
	EXPECT_EQ(sampler.min_filter, TextureFilter::linear);
	EXPECT_EQ(sampler.mag_filter, TextureFilter::linear);
	EXPECT_FLOAT_EQ(sampler.bias, 0.f);
	EXPECT_EQ(sampler.channel_map, (std::array<u8, 4>{0, 1, 2, 3}));
	EXPECT_EQ(sampler.control_map, (std::array<u8, 4>{2, 2, 2, 2}));
}

TEST(RsxTexture, LinearUploadConvertsGuestArgbToRgba)
{
	std::vector<u8> bytes(0x110, 0);
	bytes[0x100] = 255; bytes[0x101] = 255; bytes[0x102] = 0; bytes[0x103] = 0;
	bytes[0x104] = 128; bytes[0x105] = 0; bytes[0x106] = 255; bytes[0x107] = 0;
	bytes[0x100 + 8] = 64; bytes[0x100 + 9] = 0; bytes[0x100 + 10] = 0; bytes[0x100 + 11] = 255;
	bytes[0x100 + 12] = 32; bytes[0x100 + 13] = 10; bytes[0x100 + 14] = 20; bytes[0x100 + 15] = 30;

	const TextureUploadResult result = upload_texture(linear_descriptor(0x100, 2, 2, 8), local_context(bytes));

	ASSERT_TRUE(result.valid) << result.error;
	ASSERT_EQ(result.texture.width, 2u);
	ASSERT_EQ(result.texture.height, 2u);
	EXPECT_EQ(result.texture.at(0, 0), (std::array<u8, 4>{255, 0, 0, 255}));
	EXPECT_EQ(result.texture.at(1, 0), (std::array<u8, 4>{0, 255, 0, 128}));
	EXPECT_EQ(result.texture.at(0, 1), (std::array<u8, 4>{0, 0, 255, 64}));
	EXPECT_EQ(result.texture.at(1, 1), (std::array<u8, 4>{10, 20, 30, 32}));
}

TEST(RsxTexture, LinearUploadExpandsB8ChannelSwizzle)
{
	std::vector<u8> bytes(0x102, 0);
	bytes[0x100] = 0;
	bytes[0x101] = 0x80;

	TextureDescriptor descriptor = linear_descriptor(0x100, 2, 1, 2);
	descriptor.format_code = 0xa1;
	descriptor.base_format_code = 0x81;
	descriptor.format = decode_texture_format(descriptor.format_code);
	const TextureUploadResult result = upload_texture(descriptor, local_context(bytes));

	ASSERT_TRUE(result.valid) << result.error;
	ASSERT_EQ(result.texture.width, 2u);
	EXPECT_EQ(result.texture.at(0, 0), (std::array<u8, 4>{0, 0, 0, 255}));
	EXPECT_EQ(result.texture.at(1, 0), (std::array<u8, 4>{128, 128, 128, 255}));
}

TEST(RsxTexture, B8LuminanceFeedsGuestRemapAlpha)
{
	std::vector<u8> bytes(0x101, 0);
	bytes[0x100] = 0x80;

	TextureDescriptor descriptor = linear_descriptor(0x100, 1, 1, 1);
	descriptor.format_code = 0xa1;
	descriptor.base_format_code = 0x81;
	descriptor.format = decode_texture_format(descriptor.format_code);
	const TextureUploadResult uploaded = upload_texture(descriptor, local_context(bytes));
	ASSERT_TRUE(uploaded.valid) << uploaded.error;

	TextureUnitState unit = cube_texture_unit();
	unit.control1 = 0x201;
	TextureSamplerState sampler = decode_texture_sampler(unit);
	sampler.min_filter = TextureFilter::nearest;
	sampler.mag_filter = TextureFilter::nearest;
	sampler.wrap_s = TextureWrapMode::clamp;
	sampler.wrap_t = TextureWrapMode::clamp;
	sampler.wrap_r = TextureWrapMode::clamp;

	const std::array<float, 4> color = sample_texture(uploaded.texture, sampler, 0.5f, 0.5f);
	EXPECT_NEAR(color[0], 0.f, 0.001f);
	EXPECT_NEAR(color[1], 0.f, 0.001f);
	EXPECT_NEAR(color[2], 0.f, 0.001f);
	EXPECT_NEAR(color[3], 128.f / 255.f, 0.001f);
}

TEST(RsxTexture, SwizzledB8UploadReportsUnsupportedSwizzle)
{
	std::vector<u8> bytes(64, 0);
	TextureDescriptor descriptor = swizzled_descriptor(0, 4, 4, 16);
	descriptor.format_code = 0x81;
	descriptor.base_format_code = 0x81;
	descriptor.format = decode_texture_format(descriptor.format_code);
	const TextureUploadResult result = upload_texture(descriptor, local_context(bytes));

	EXPECT_FALSE(result.valid);
	EXPECT_EQ(result.error, "unsupported texture swizzle for this format");
}

TEST(RsxTexture, SwizzledUploadAppliesMortonOrder)
{
	std::vector<u8> bytes(64, 0);
	for (u32 i = 0; i < 16; ++i)
	{
		bytes[i * 4] = static_cast<u8>(i);
	}

	const TextureUploadResult result = upload_texture(swizzled_descriptor(0, 4, 4, 16), local_context(bytes));

	ASSERT_TRUE(result.valid) << result.error;
	const std::array<u8, 16> expected = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};
	for (u32 i = 0; i < expected.size(); ++i)
	{
		EXPECT_EQ(result.texture.pixels[i][3], expected[i]);
	}
}

TEST(RsxTexture, SamplerClampsAndBlendsLinearTexels)
{
	const UploadedTexture texture = make_2x2_texture();
	TextureSamplerState sampler;
	sampler.wrap_s = TextureWrapMode::clamp;
	sampler.wrap_t = TextureWrapMode::clamp;
	sampler.min_filter = TextureFilter::linear;
	sampler.mag_filter = TextureFilter::linear;

	const std::array<float, 4> color = sample_texture(texture, sampler, 0.5f, 0.5f);
	EXPECT_NEAR(color[0], 0.5f, 0.001f);
	EXPECT_NEAR(color[1], 0.5f, 0.001f);
	EXPECT_NEAR(color[2], 0.5f, 0.001f);
	EXPECT_NEAR(color[3], 1.f, 0.001f);
}

TEST(RsxTexture, SamplerWrapsAndUsesBorderColor)
{
	const UploadedTexture texture = make_2x2_texture();
	TextureSamplerState sampler;
	sampler.mag_filter = TextureFilter::nearest;
	sampler.wrap_s = TextureWrapMode::wrap;
	sampler.wrap_t = TextureWrapMode::clamp;

	std::array<float, 4> color = sample_texture(texture, sampler, -0.25f, 0.25f);
	EXPECT_NEAR(color[0], 0.f, 0.001f);
	EXPECT_NEAR(color[1], 1.f, 0.001f);
	EXPECT_NEAR(color[2], 0.f, 0.001f);

	sampler.wrap_s = TextureWrapMode::border;
	sampler.border_color = {0.25f, 0.5f, 0.75f, 1.f};
	color = sample_texture(texture, sampler, -0.25f, 0.25f);
	EXPECT_NEAR(color[0], 0.25f, 0.001f);
	EXPECT_NEAR(color[1], 0.5f, 0.001f);
	EXPECT_NEAR(color[2], 0.75f, 0.001f);
	EXPECT_NEAR(color[3], 1.f, 0.001f);
}

TEST(RsxTexture, SamplerAppliesChannelRemap)
{
	const UploadedTexture texture = make_2x2_texture();
	TextureSamplerState sampler;
	sampler.mag_filter = TextureFilter::nearest;
	sampler.wrap_s = TextureWrapMode::clamp;
	sampler.wrap_t = TextureWrapMode::clamp;
	sampler.control_map = {2, 0, 1, 2};

	const std::array<float, 4> color = sample_texture(texture, sampler, 0.25f, 0.25f);
	EXPECT_NEAR(color[0], 0.f, 0.001f);
	EXPECT_NEAR(color[1], 1.f, 0.001f);
	EXPECT_NEAR(color[2], 0.f, 0.001f);
	EXPECT_NEAR(color[3], 1.f, 0.001f);
}
