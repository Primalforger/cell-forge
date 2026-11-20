#include "render_state.h"

#include <bit>

namespace cellforge::rsx {
namespace {

constexpr u32 kRegSurfaceClipHorizontal = 0x0200;
constexpr u32 kRegSurfaceClipVertical = 0x0204;
constexpr u32 kRegSurfaceFormat = 0x0208;
constexpr u32 kRegSurfacePitchA = 0x020c;
constexpr u32 kRegSurfaceColorAOffset = 0x0210;
constexpr u32 kRegSurfaceZetaOffset = 0x0214;
constexpr u32 kRegSurfaceColorBOffset = 0x0218;
constexpr u32 kRegSurfacePitchB = 0x021c;
constexpr u32 kRegSurfaceColorTarget = 0x0220;
constexpr u32 kRegSurfacePitchZ = 0x022c;
constexpr u32 kRegSurfacePitchC = 0x0280;
constexpr u32 kRegSurfacePitchD = 0x0284;
constexpr u32 kRegSurfaceColorCOffset = 0x0288;
constexpr u32 kRegSurfaceColorDOffset = 0x028c;
constexpr u32 kRegScissorHorizontal = 0x08c0;
constexpr u32 kRegScissorVertical = 0x08c4;
constexpr u32 kRegViewportHorizontal = 0x0a00;
constexpr u32 kRegViewportVertical = 0x0a04;
constexpr u32 kRegViewportOffset = 0x0a20;
constexpr u32 kRegViewportScale = 0x0a30;
constexpr u32 kRegTextureOffset = 0x1a00;
constexpr u32 kTextureUnitStride = 0x20;
constexpr u32 kTextureUnitCount = 16;
constexpr u32 kRegTextureControl3 = 0x1840;
constexpr u32 kRegBlendEnable = 0x0310;
constexpr u32 kRegBlendSourceFactor = 0x0314;
constexpr u32 kRegBlendDestinationFactor = 0x0318;
constexpr u32 kRegBlendColor = 0x031c;
constexpr u32 kRegBlendEquation = 0x0320;
constexpr u32 kRegColorMask = 0x0324;
constexpr u32 kRegStencilTestEnable = 0x0328;
constexpr u32 kRegStencilMask = 0x032c;
constexpr u32 kRegStencilFunction = 0x0330;
constexpr u32 kRegStencilFunctionReference = 0x0334;
constexpr u32 kRegStencilFunctionMask = 0x0338;
constexpr u32 kRegStencilOperationFail = 0x033c;
constexpr u32 kRegStencilOperationZFail = 0x0340;
constexpr u32 kRegStencilOperationZPass = 0x0344;
constexpr u32 kRegTwoSidedStencilTestEnable = 0x0348;
constexpr u32 kRegBackStencilMask = 0x034c;
constexpr u32 kRegBackStencilFunction = 0x0350;
constexpr u32 kRegBackStencilFunctionReference = 0x0354;
constexpr u32 kRegBackStencilFunctionMask = 0x0358;
constexpr u32 kRegBackStencilOperationFail = 0x035c;
constexpr u32 kRegBackStencilOperationZFail = 0x0360;
constexpr u32 kRegBackStencilOperationZPass = 0x0364;
constexpr u32 kRegBlendColor2 = 0x037c;
constexpr u32 kRegDepthBoundsTestEnable = 0x0380;
constexpr u32 kRegDepthBoundsMin = 0x0384;
constexpr u32 kRegDepthBoundsMax = 0x0388;
constexpr u32 kRegDepthFunction = 0x0a6c;
constexpr u32 kRegDepthMask = 0x0a70;
constexpr u32 kRegDepthTestEnable = 0x0a74;
constexpr u32 kRegZMinMaxControl = 0x1d78;
constexpr u32 kRegZStencilClearValue = 0x1d8c;
constexpr u32 kRegColorClearValue = 0x1d90;
constexpr u32 kRegClearSurface = 0x1d94;
constexpr u32 kRegClearRectHorizontal = 0x1d98;
constexpr u32 kRegClearRectVertical = 0x1d9c;

bool in_range(u32 value, u32 start, u32 end)
{
	return value >= start && value < end;
}

CpuCompareFunction comparison_function(u32 value)
{
	switch (value & 0x7u)
	{
	case 0: return CpuCompareFunction::never;
	case 1: return CpuCompareFunction::less;
	case 2: return CpuCompareFunction::equal;
	case 3: return CpuCompareFunction::less_or_equal;
	case 4: return CpuCompareFunction::greater;
	case 5: return CpuCompareFunction::not_equal;
	case 6: return CpuCompareFunction::greater_or_equal;
	default: return CpuCompareFunction::always;
	}
}

CpuStencilOperation stencil_operation(u32 value)
{
	switch (value)
	{
	case 0x1e00: return CpuStencilOperation::keep;
	case 0x0000: return CpuStencilOperation::zero;
	case 0x1e01: return CpuStencilOperation::replace;
	case 0x1e02: return CpuStencilOperation::increment;
	case 0x1e03: return CpuStencilOperation::decrement;
	case 0x150a: return CpuStencilOperation::invert;
	case 0x8507: return CpuStencilOperation::increment_wrap;
	case 0x8508: return CpuStencilOperation::decrement_wrap;
	default: return CpuStencilOperation::keep;
	}
}

CpuBlendFactor blend_factor(u32 value)
{
	switch (value)
	{
	case 0x0000: return CpuBlendFactor::zero;
	case 0x0001: return CpuBlendFactor::one;
	case 0x0300: return CpuBlendFactor::source_color;
	case 0x0301: return CpuBlendFactor::one_minus_source_color;
	case 0x0302: return CpuBlendFactor::source_alpha;
	case 0x0303: return CpuBlendFactor::one_minus_source_alpha;
	case 0x0304: return CpuBlendFactor::destination_alpha;
	case 0x0305: return CpuBlendFactor::one_minus_destination_alpha;
	case 0x0306: return CpuBlendFactor::destination_color;
	case 0x0307: return CpuBlendFactor::one_minus_destination_color;
	case 0x0308: return CpuBlendFactor::source_alpha_saturate;
	case 0x8001: return CpuBlendFactor::constant_color;
	case 0x8002: return CpuBlendFactor::one_minus_constant_color;
	case 0x8003: return CpuBlendFactor::constant_alpha;
	case 0x8004: return CpuBlendFactor::one_minus_constant_alpha;
	default: return CpuBlendFactor::zero;
	}
}

CpuBlendEquation blend_equation(u32 value)
{
	switch (value & 0xffffu)
	{
	case 0x8006: return CpuBlendEquation::add;
	case 0x8007: return CpuBlendEquation::minimum;
	case 0x8008: return CpuBlendEquation::maximum;
	case 0x800a: return CpuBlendEquation::subtract;
	case 0x800b: return CpuBlendEquation::reverse_subtract;
	case 0xf005: return CpuBlendEquation::reverse_subtract_signed;
	case 0xf006: return CpuBlendEquation::add_signed;
	case 0xf007: return CpuBlendEquation::reverse_add_signed;
	default: return CpuBlendEquation::add;
	}
}

SurfaceColorFormat surface_color_format(u32 value)
{
	switch (value & 0x1fu)
	{
	case 1: return SurfaceColorFormat::x1r5g5b5_z1r5g5b5;
	case 2: return SurfaceColorFormat::x1r5g5b5_o1r5g5b5;
	case 3: return SurfaceColorFormat::r5g6b5;
	case 4: return SurfaceColorFormat::x8r8g8b8_z8r8g8b8;
	case 5: return SurfaceColorFormat::x8r8g8b8_o8r8g8b8;
	case 8: return SurfaceColorFormat::a8r8g8b8;
	case 9: return SurfaceColorFormat::b8;
	case 10: return SurfaceColorFormat::g8b8;
	case 11: return SurfaceColorFormat::w16z16y16x16;
	case 12: return SurfaceColorFormat::w32z32y32x32;
	case 13: return SurfaceColorFormat::x32;
	case 14: return SurfaceColorFormat::x8b8g8r8_z8b8g8r8;
	case 15: return SurfaceColorFormat::x8b8g8r8_o8b8g8r8;
	case 16: return SurfaceColorFormat::a8b8g8r8;
	default: return SurfaceColorFormat::unknown;
	}
}

SurfaceDepthFormat surface_depth_format(u32 value)
{
	switch ((value >> 5) & 0x7u)
	{
	case 1: return SurfaceDepthFormat::z16;
	case 2: return SurfaceDepthFormat::z24s8;
	default: return SurfaceDepthFormat::unknown;
	}
}

std::array<float, 4> blend_color(u32 value)
{
	return {static_cast<float>((value >> 16) & 0xffu) / 255.f,
	        static_cast<float>((value >> 8) & 0xffu) / 255.f,
	        static_cast<float>(value & 0xffu) / 255.f,
	        static_cast<float>((value >> 24) & 0xffu) / 255.f};
}

std::array<bool, 4> color_mask(u32 value)
{
	return {(value & (1u << 16)) != 0, (value & (1u << 8)) != 0,
	        (value & 1u) != 0, (value & (1u << 24)) != 0};
}

void observe_stencil_face(StencilFaceState& face, u32 function, u32 reference, u32 function_mask,
                          u32 fail, u32 zfail, u32 zpass)
{
	face.function_seen = true;
	face.function_raw = function;
	face.function = comparison_function(function);
	face.reference_seen = true;
	face.reference = static_cast<u8>(reference & 0xffu);
	face.function_mask_seen = true;
	face.function_mask = static_cast<u8>(function_mask & 0xffu);
	face.fail_seen = true;
	face.fail_raw = fail;
	face.fail = stencil_operation(fail);
	face.zfail_seen = true;
	face.zfail_raw = zfail;
	face.zfail = stencil_operation(zfail);
	face.zpass_seen = true;
	face.zpass_raw = zpass;
	face.zpass = stencil_operation(zpass);
}

} // namespace

void PipelineState::observe(const RegisterPair& pair)
{
	const u32 method = pair.reg;
	const u32 value = pair.value;

	if (method == kRegSurfaceClipHorizontal)
	{
		surface.clip_horizontal_seen = true;
		surface.clip_horizontal = value;
	}
	else if (method == kRegSurfaceClipVertical)
	{
		surface.clip_vertical_seen = true;
		surface.clip_vertical = value;
	}
	else if (method == kRegSurfaceFormat)
	{
		surface.format_seen = true;
		surface.format = value;
		surface.color_format = surface_color_format(value);
		surface.depth_format = surface_depth_format(value);
		surface.raster_type = (value >> 8) & 0xfu;
		surface.antialias = (value >> 12) & 0xfu;
	}
	else if (method == kRegSurfacePitchA)
	{
		surface.pitch_a_seen = true;
		surface.pitch_a = value;
	}
	else if (method == kRegSurfaceColorAOffset)
	{
		surface.color_a_offset_seen = true;
		surface.color_a_offset = value;
	}
	else if (method == kRegSurfaceZetaOffset)
	{
		surface.zeta_offset_seen = true;
		surface.zeta_offset = value;
	}
	else if (method == kRegSurfaceColorBOffset)
	{
		surface.color_b_offset_seen = true;
		surface.color_b_offset = value;
	}
	else if (method == kRegSurfacePitchB)
	{
		surface.pitch_b_seen = true;
		surface.pitch_b = value;
	}
	else if (method == kRegSurfaceColorTarget)
	{
		surface.color_target_seen = true;
		surface.color_target = value;
	}
	else if (method == kRegSurfacePitchZ)
	{
		surface.pitch_z_seen = true;
		surface.pitch_z = value;
	}
	else if (method == kRegSurfacePitchC)
	{
		surface.pitch_c_seen = true;
		surface.pitch_c = value;
	}
	else if (method == kRegSurfacePitchD)
	{
		surface.pitch_d_seen = true;
		surface.pitch_d = value;
	}
	else if (method == kRegSurfaceColorCOffset)
	{
		surface.color_c_offset_seen = true;
		surface.color_c_offset = value;
	}
	else if (method == kRegSurfaceColorDOffset)
	{
		surface.color_d_offset_seen = true;
		surface.color_d_offset = value;
	}
	else if (method == kRegScissorHorizontal)
	{
		scissor.horizontal_seen = true;
		scissor.horizontal = value;
		scissor.origin_x = value & 0xffffu;
		scissor.width = value >> 16;
	}
	else if (method == kRegScissorVertical)
	{
		scissor.vertical_seen = true;
		scissor.vertical = value;
		scissor.origin_y = value & 0xffffu;
		scissor.height = value >> 16;
	}
	else if (method == kRegViewportHorizontal)
	{
		viewport.horizontal_seen = true;
		viewport.horizontal = value;
		viewport.origin_x = value & 0xffffu;
		viewport.width = value >> 16;
	}
	else if (method == kRegViewportVertical)
	{
		viewport.vertical_seen = true;
		viewport.vertical = value;
		viewport.origin_y = value & 0xffffu;
		viewport.height = value >> 16;
	}
	else if (in_range(method, kRegViewportOffset, kRegViewportOffset + 16) && (method & 3u) == 0)
	{
		const u32 index = (method - kRegViewportOffset) / 4;
		viewport.offset_seen[index] = true;
		viewport.offset_bits[index] = value;
		viewport.offset[index] = std::bit_cast<float>(value);
	}
	else if (in_range(method, kRegViewportScale, kRegViewportScale + 16) && (method & 3u) == 0)
	{
		const u32 index = (method - kRegViewportScale) / 4;
		viewport.scale_seen[index] = true;
		viewport.scale_bits[index] = value;
		viewport.scale[index] = std::bit_cast<float>(value);
	}
	else if (in_range(method, kRegTextureOffset,
	                  kRegTextureOffset + kTextureUnitCount * kTextureUnitStride))
	{
		const u32 unit = (method - kRegTextureOffset) / kTextureUnitStride;
		const u32 reg = (method - kRegTextureOffset) % kTextureUnitStride;
		TextureUnitState& tex = texture.units[unit];
		switch (reg)
		{
		case 0x00: tex.offset_seen = true; tex.offset = value; break;
		case 0x04: tex.format_seen = true; tex.format = value; break;
		case 0x08: tex.address_seen = true; tex.address = value; break;
		case 0x0c: tex.control0_seen = true; tex.control0 = value; break;
		case 0x10: tex.control1_seen = true; tex.control1 = value; break;
		case 0x14: tex.filter_seen = true; tex.filter = value; break;
		case 0x18: tex.image_rect_seen = true; tex.image_rect = value; break;
		case 0x1c: tex.border_color_seen = true; tex.border_color = value; break;
		default: break;
		}
	}
	else if (in_range(method, kRegTextureControl3, kRegTextureControl3 + kTextureUnitCount))
	{
		TextureUnitState& tex = texture.units[method - kRegTextureControl3];
		tex.control3_seen = true;
		tex.control3 = value;
	}
	else if (method == kRegBlendEnable)
	{
		blend.enable_seen = true;
		blend.enabled = value != 0;
	}
	else if (method == kRegBlendSourceFactor)
	{
		blend.source_factor_seen = true;
		blend.source_factor_raw = value;
		blend.source_rgb = blend_factor(value & 0xffffu);
		blend.source_alpha = blend_factor(value >> 16);
	}
	else if (method == kRegBlendDestinationFactor)
	{
		blend.destination_factor_seen = true;
		blend.destination_factor_raw = value;
		blend.destination_rgb = blend_factor(value & 0xffffu);
		blend.destination_alpha = blend_factor(value >> 16);
	}
	else if (method == kRegBlendColor)
	{
		blend.color_seen = true;
		blend.color_raw = value;
		blend.color = blend_color(value);
	}
	else if (method == kRegBlendColor2)
	{
		blend.color2_seen = true;
		blend.color2_raw = value;
	}
	else if (method == kRegBlendEquation)
	{
		blend.equation_seen = true;
		blend.equation_raw = value;
		blend.equation_rgb = blend_equation(value & 0xffffu);
		blend.equation_alpha = blend_equation(value >> 16);
	}
	else if (method == kRegColorMask)
	{
		blend.color_mask_seen = true;
		blend.color_mask_raw = value;
		blend.color_write_mask = color_mask(value);
	}
	else if (method == kRegStencilTestEnable)
	{
		stencil.test_enabled_seen = true;
		stencil.test_enabled = value != 0;
	}
	else if (method == kRegStencilMask)
	{
		stencil.mask_seen = true;
		stencil.mask = static_cast<u8>(value & 0xffu);
	}
	else if (method == kRegStencilFunction)
	{
		stencil.front.function_seen = true;
		stencil.front.function_raw = value;
		stencil.front.function = comparison_function(value);
	}
	else if (method == kRegStencilFunctionReference)
	{
		stencil.front.reference_seen = true;
		stencil.front.reference = static_cast<u8>(value & 0xffu);
	}
	else if (method == kRegStencilFunctionMask)
	{
		stencil.front.function_mask_seen = true;
		stencil.front.function_mask = static_cast<u8>(value & 0xffu);
	}
	else if (method == kRegStencilOperationFail)
	{
		stencil.front.fail_seen = true;
		stencil.front.fail_raw = value;
		stencil.front.fail = stencil_operation(value);
	}
	else if (method == kRegStencilOperationZFail)
	{
		stencil.front.zfail_seen = true;
		stencil.front.zfail_raw = value;
		stencil.front.zfail = stencil_operation(value);
	}
	else if (method == kRegStencilOperationZPass)
	{
		stencil.front.zpass_seen = true;
		stencil.front.zpass_raw = value;
		stencil.front.zpass = stencil_operation(value);
	}
	else if (method == kRegTwoSidedStencilTestEnable)
	{
		stencil.two_sided_seen = true;
		stencil.two_sided = value != 0;
	}
	else if (method == kRegBackStencilMask)
	{
		stencil.back_mask_seen = true;
		stencil.back_mask = static_cast<u8>(value & 0xffu);
	}
	else if (method == kRegBackStencilFunction)
	{
		stencil.back.function_seen = true;
		stencil.back.function_raw = value;
		stencil.back.function = comparison_function(value);
	}
	else if (method == kRegBackStencilFunctionReference)
	{
		stencil.back.reference_seen = true;
		stencil.back.reference = static_cast<u8>(value & 0xffu);
	}
	else if (method == kRegBackStencilFunctionMask)
	{
		stencil.back.function_mask_seen = true;
		stencil.back.function_mask = static_cast<u8>(value & 0xffu);
	}
	else if (method == kRegBackStencilOperationFail)
	{
		stencil.back.fail_seen = true;
		stencil.back.fail_raw = value;
		stencil.back.fail = stencil_operation(value);
	}
	else if (method == kRegBackStencilOperationZFail)
	{
		stencil.back.zfail_seen = true;
		stencil.back.zfail_raw = value;
		stencil.back.zfail = stencil_operation(value);
	}
	else if (method == kRegBackStencilOperationZPass)
	{
		stencil.back.zpass_seen = true;
		stencil.back.zpass_raw = value;
		stencil.back.zpass = stencil_operation(value);
	}
	else if (method == kRegDepthTestEnable)
	{
		depth.test_enabled_seen = true;
		depth.test_enabled = value != 0;
	}
	else if (method == kRegDepthMask)
	{
		depth.write_enabled_seen = true;
		depth.write_enabled = value != 0;
	}
	else if (method == kRegDepthFunction)
	{
		depth.function_seen = true;
		depth.function_raw = value;
		depth.function = comparison_function(value);
	}
	else if (method == kRegDepthBoundsTestEnable)
	{
		depth.bounds_test_enabled_seen = true;
		depth.bounds_test_enabled = value != 0;
	}
	else if (method == kRegDepthBoundsMin)
	{
		depth.bounds_min_seen = true;
		depth.bounds_min = std::bit_cast<float>(value);
	}
	else if (method == kRegDepthBoundsMax)
	{
		depth.bounds_max_seen = true;
		depth.bounds_max = std::bit_cast<float>(value);
	}
	else if (method == kRegZMinMaxControl)
	{
		depth.clip_control_seen = true;
		depth.clip_control_raw = value;
		depth.depth_clip_enabled = (value & 0xfu) != 0;
		depth.depth_clamp_enabled = ((value >> 4) & 0xfu) != 0;
		depth.depth_clip_ignore_w = ((value >> 8) & 0xfu) != 0;
	}
	else if (method == kRegColorClearValue)
	{
		clear.color_seen = true;
		clear.color_raw = value;
		clear.color = {(static_cast<u8>((value >> 16) & 0xffu)),
		               (static_cast<u8>((value >> 8) & 0xffu)),
		               (static_cast<u8>(value & 0xffu)),
		               (static_cast<u8>((value >> 24) & 0xffu))};
	}
	else if (method == kRegZStencilClearValue)
	{
		clear.zstencil_seen = true;
		clear.zstencil_raw = value;
		clear.stencil = static_cast<u8>(value & 0xffu);
		clear.z16 = value & 0xffffu;
		clear.z24 = (value >> 8) & 0xffffffu;
	}
	else if (method == kRegClearSurface)
	{
		clear.surface_seen = true;
		clear.surface_raw = value;
	}
	else if (method == kRegClearRectHorizontal)
	{
		clear.rect_horizontal_seen = true;
		clear.rect_horizontal = value;
	}
	else if (method == kRegClearRectVertical)
	{
		clear.rect_vertical_seen = true;
		clear.rect_vertical = value;
	}
}

} // namespace cellforge::rsx
