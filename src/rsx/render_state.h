#pragma once

#include "cpu_rasterizer.h"
#include "fifo.h"

#include <array>
#include <cstdint>

namespace cellforge::rsx {

enum class SurfaceColorFormat : u8
{
	unknown = 0,
	x1r5g5b5_z1r5g5b5 = 1,
	x1r5g5b5_o1r5g5b5 = 2,
	r5g6b5 = 3,
	x8r8g8b8_z8r8g8b8 = 4,
	x8r8g8b8_o8r8g8b8 = 5,
	a8r8g8b8 = 8,
	b8 = 9,
	g8b8 = 10,
	w16z16y16x16 = 11,
	w32z32y32x32 = 12,
	x32 = 13,
	x8b8g8r8_z8b8g8r8 = 14,
	x8b8g8r8_o8b8g8r8 = 15,
	a8b8g8r8 = 16,
};

enum class SurfaceDepthFormat : u8
{
	unknown = 0,
	z16 = 1,
	z24s8 = 2,
};

struct SurfaceState
{
	bool clip_horizontal_seen = false;
	bool clip_vertical_seen = false;
	bool format_seen = false;
	bool pitch_a_seen = false;
	bool color_a_offset_seen = false;
	bool zeta_offset_seen = false;
	bool pitch_b_seen = false;
	bool color_b_offset_seen = false;
	bool color_target_seen = false;
	bool pitch_z_seen = false;
	bool pitch_c_seen = false;
	bool pitch_d_seen = false;
	bool color_c_offset_seen = false;
	bool color_d_offset_seen = false;

	u32 clip_horizontal = 0;
	u32 clip_vertical = 0;
	u32 format = 0;
	u32 pitch_a = 0;
	u32 color_a_offset = 0;
	u32 zeta_offset = 0;
	u32 pitch_b = 0;
	u32 color_b_offset = 0;
	u32 color_target = 0;
	u32 pitch_z = 0;
	u32 pitch_c = 0;
	u32 pitch_d = 0;
	u32 color_c_offset = 0;
	u32 color_d_offset = 0;

	SurfaceColorFormat color_format = SurfaceColorFormat::unknown;
	SurfaceDepthFormat depth_format = SurfaceDepthFormat::unknown;
	u32 raster_type = 0;
	u32 antialias = 0;

	u32 clip_x() const { return clip_horizontal & 0xffffu; }
	u32 clip_y() const { return clip_vertical & 0xffffu; }
	u32 clip_width() const { return clip_horizontal >> 16; }
	u32 clip_height() const { return clip_vertical >> 16; }
};

struct ViewportState
{
	bool horizontal_seen = false;
	bool vertical_seen = false;
	std::array<bool, 4> offset_seen{};
	std::array<bool, 4> scale_seen{};
	u32 horizontal = 0;
	u32 vertical = 0;
	u32 origin_x = 0;
	u32 origin_y = 0;
	u32 width = 0;
	u32 height = 0;
	std::array<u32, 4> offset_bits{};
	std::array<u32, 4> scale_bits{};
	std::array<float, 4> offset{};
	std::array<float, 4> scale{};

	bool xy_transform_seen() const { return offset_seen[0] && offset_seen[1] && scale_seen[0] && scale_seen[1]; }
	bool z_transform_seen() const { return offset_seen[2] && scale_seen[2]; }
};

struct ScissorState
{
	bool horizontal_seen = false;
	bool vertical_seen = false;
	u32 horizontal = 0;
	u32 vertical = 0;
	u32 origin_x = 0;
	u32 origin_y = 0;
	u32 width = 0;
	u32 height = 0;

	bool seen() const { return horizontal_seen && vertical_seen; }
};

struct BlendState
{
	bool enable_seen = false;
	bool enabled = false;
	bool source_factor_seen = false;
	bool destination_factor_seen = false;
	bool equation_seen = false;
	bool color_seen = false;
	bool color2_seen = false;
	bool color_mask_seen = false;
	u32 source_factor_raw = 0;
	u32 destination_factor_raw = 0;
	u32 equation_raw = 0;
	u32 color_raw = 0;
	u32 color2_raw = 0;
	u32 color_mask_raw = 0;
	CpuBlendFactor source_rgb = CpuBlendFactor::one;
	CpuBlendFactor source_alpha = CpuBlendFactor::one;
	CpuBlendFactor destination_rgb = CpuBlendFactor::zero;
	CpuBlendFactor destination_alpha = CpuBlendFactor::zero;
	CpuBlendEquation equation_rgb = CpuBlendEquation::add;
	CpuBlendEquation equation_alpha = CpuBlendEquation::add;
	std::array<float, 4> color{};
	std::array<bool, 4> color_write_mask{true, true, true, true};
};

struct DepthState
{
	bool test_enabled_seen = false;
	bool test_enabled = false;
	bool write_enabled_seen = false;
	bool write_enabled = false;
	bool function_seen = false;
	bool bounds_test_enabled_seen = false;
	bool bounds_test_enabled = false;
	bool bounds_min_seen = false;
	bool bounds_max_seen = false;
	bool clip_control_seen = false;
	u32 function_raw = 0;
	float bounds_min = 0.f;
	float bounds_max = 1.f;
	u32 clip_control_raw = 0;
	CpuCompareFunction function = CpuCompareFunction::always;
	bool depth_clip_enabled = true;
	bool depth_clamp_enabled = false;
	bool depth_clip_ignore_w = false;
};

struct StencilFaceState
{
	bool function_seen = false;
	bool reference_seen = false;
	bool function_mask_seen = false;
	bool fail_seen = false;
	bool zfail_seen = false;
	bool zpass_seen = false;
	u32 function_raw = 0;
	u8 reference = 0;
	u8 function_mask = 0xff;
	u32 fail_raw = 0;
	u32 zfail_raw = 0;
	u32 zpass_raw = 0;
	CpuCompareFunction function = CpuCompareFunction::always;
	CpuStencilOperation fail = CpuStencilOperation::keep;
	CpuStencilOperation zfail = CpuStencilOperation::keep;
	CpuStencilOperation zpass = CpuStencilOperation::keep;
};

struct StencilState
{
	bool test_enabled_seen = false;
	bool test_enabled = false;
	bool two_sided_seen = false;
	bool two_sided = false;
	bool mask_seen = false;
	bool back_mask_seen = false;
	u8 mask = 0xff;
	u8 back_mask = 0xff;
	StencilFaceState front;
	StencilFaceState back;
};

struct ClearState
{
	bool color_seen = false;
	bool zstencil_seen = false;
	bool surface_seen = false;
	bool rect_horizontal_seen = false;
	bool rect_vertical_seen = false;
	u32 color_raw = 0;
	u32 zstencil_raw = 0;
	u32 surface_raw = 0;
	u32 rect_horizontal = 0;
	u32 rect_vertical = 0;
	std::array<u8, 4> color{};
	u8 stencil = 0;
	u32 z16 = 0;
	u32 z24 = 0;

	bool clear_color() const { return (surface_raw & 0xf0u) != 0; }
	bool clear_depth() const { return (surface_raw & 0x01u) != 0; }
	bool clear_stencil() const { return (surface_raw & 0x02u) != 0; }
	u32 rect_x() const { return rect_horizontal & 0xffffu; }
	u32 rect_y() const { return rect_vertical & 0xffffu; }
	u32 rect_width() const { return rect_horizontal >> 16; }
	u32 rect_height() const { return rect_vertical >> 16; }
	bool rect_seen() const { return rect_horizontal_seen && rect_vertical_seen; }
};

struct TextureUnitState
{
	bool offset_seen = false;
	bool format_seen = false;
	bool address_seen = false;
	bool control0_seen = false;
	bool control1_seen = false;
	bool filter_seen = false;
	bool image_rect_seen = false;
	bool border_color_seen = false;
	bool control3_seen = false;

	u32 offset = 0;
	u32 format = 0;
	u32 address = 0;
	u32 control0 = 0;
	u32 control1 = 0;
	u32 filter = 0;
	u32 image_rect = 0;
	u32 border_color = 0;
	u32 control3 = 0;

	u32 location_code() const { return format & 3u; }
	bool cubemap() const { return (format & (1u << 2)) != 0; }
	u32 border_type() const { return (format >> 3) & 1u; }
	u32 dimension_code() const { return (format >> 4) & 0xfu; }
	u32 format_code() const { return (format >> 8) & 0xffu; }
	u32 format_base_code() const { return format_code() & ~0x60u; }
	bool linear() const { return (format_code() & 0x20u) != 0; }
	bool unnormalized() const { return (format_code() & 0x40u) != 0; }
	bool swizzled() const { return !linear(); }
	u32 mipmap() const { return format >> 16; }
	u32 width() const { return image_rect >> 16; }
	u32 height() const { return image_rect & 0xffffu; }
	u32 pitch() const { return control3 & 0xfffffu; }
	u32 depth() const { return (control3 >> 20) & 0xfffu; }
	bool enabled() const { return (control0 & 0x80000000u) != 0; }
	bool seen() const
	{
		return offset_seen || format_seen || address_seen || control0_seen || control1_seen ||
		       filter_seen || image_rect_seen || border_color_seen || control3_seen;
	}
};

struct TextureState
{
	std::array<TextureUnitState, 16> units{};
};

struct PipelineState
{
	SurfaceState surface;
	ViewportState viewport;
	ScissorState scissor;
	BlendState blend;
	DepthState depth;
	StencilState stencil;
	ClearState clear;
	TextureState texture;

	void observe(const RegisterPair& pair);
	void reset() { *this = PipelineState{}; }
};

} // namespace cellforge::rsx
