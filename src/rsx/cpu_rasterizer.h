#pragma once

#include "shader_interpreter.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cellforge::rsx {

struct CpuFragmentAttributes
{
	// Fragment input bank indexed like FragmentShaderInputs::attributes. WPOS
	// (index 0) is supplied in target pixel coordinates with interpolated 1/w
	// in the w component; the remaining attributes are interpolated
	// perspective-correctly.
	std::array<ShaderVec4, 15> values{};
	std::bitset<15> valid{};
};

struct CpuRasterVertex
{
	// Homogeneous clip-space position, before perspective divide.
	ShaderVec4 position{};
	// Smoothly interpolated, perspective-correct RGBA color. Used when
	// CpuRasterConfig::fragment_shader is not set.
	ShaderVec4 color{};
	// Per-vertex fragment inputs, interpolated per pixel before the optional
	// fragment shader is invoked.
	CpuFragmentAttributes attributes{};
};

struct CpuScissorRect
{
	u32 x = 0;
	u32 y = 0;
	u32 width = 0;
	u32 height = 0;
};

enum class CpuCompareFunction : u8
{
	never,
	less,
	equal,
	less_or_equal,
	greater,
	not_equal,
	greater_or_equal,
	always,
};

enum class CpuStencilOperation : u8
{
	keep,
	zero,
	replace,
	increment,
	decrement,
	invert,
	increment_wrap,
	decrement_wrap,
};

enum class CpuBlendFactor : u8
{
	zero,
	one,
	source_color,
	one_minus_source_color,
	destination_color,
	one_minus_destination_color,
	source_alpha,
	one_minus_source_alpha,
	destination_alpha,
	one_minus_destination_alpha,
	source_alpha_saturate,
	constant_color,
	one_minus_constant_color,
	constant_alpha,
	one_minus_constant_alpha,
};

enum class CpuBlendEquation : u8
{
	add,
	minimum,
	maximum,
	subtract,
	reverse_subtract,
	reverse_subtract_signed,
	add_signed,
	reverse_add_signed,
};

struct CpuViewportTransform
{
	std::array<float, 4> offset{};
	std::array<float, 4> scale{1.f, 1.f, 1.f, 1.f};
};

struct CpuDepthState
{
	bool test_enabled = false;
	bool write_enabled = false;
	CpuCompareFunction function = CpuCompareFunction::always;
	bool bounds_test_enabled = false;
	float bounds_min = 0.f;
	float bounds_max = 1.f;
};

struct CpuStencilFaceState
{
	CpuCompareFunction function = CpuCompareFunction::always;
	CpuStencilOperation fail = CpuStencilOperation::keep;
	CpuStencilOperation zfail = CpuStencilOperation::keep;
	CpuStencilOperation zpass = CpuStencilOperation::keep;
};

struct CpuStencilState
{
	bool enabled = false;
	u8 read_mask = 0xff;
	u8 write_mask = 0xff;
	u8 reference = 0;
	CpuStencilFaceState front;
	CpuStencilFaceState back;
	bool two_sided = false;
};

struct CpuBlendState
{
	bool enabled = false;
	CpuBlendFactor source_rgb = CpuBlendFactor::one;
	CpuBlendFactor source_alpha = CpuBlendFactor::one;
	CpuBlendFactor destination_rgb = CpuBlendFactor::zero;
	CpuBlendFactor destination_alpha = CpuBlendFactor::zero;
	CpuBlendEquation equation_rgb = CpuBlendEquation::add;
	CpuBlendEquation equation_alpha = CpuBlendEquation::add;
	std::array<float, 4> constant{};
	std::array<bool, 4> write_mask{true, true, true, true};
};

struct CpuRasterConfig
{
	u32 width = 0;
	u32 height = 0;
	std::array<u8, 4> clear_rgba{0, 0, 0, 0};
	std::array<bool, 4> clear_color_mask{true, true, true, true};
	// If absent, the full target is used. The rectangle is clipped to target
	// bounds; arithmetic is checked before the pixel buffer is allocated.
	std::optional<CpuScissorRect> scissor;
	std::optional<CpuScissorRect> clear_rect;
	std::optional<CpuViewportTransform> viewport;
	CpuDepthState depth{};
	CpuStencilState stencil{};
	CpuBlendState blend{};
	float clear_depth = 1.f;
	u8 clear_stencil = 0;
	bool clear_color_buffer = true;
	bool clear_depth_buffer = false;
	bool clear_stencil_buffer = false;
	// False performs the same clipping and coverage count without allocating or
	// writing the RGBA buffer. Useful when searching draw streams for coverage.
	bool produce_pixels = true;
	// Optional per-pixel fragment shader. When set, the rasterizer
	// perspective-correctly interpolates each coverage sample's fragment
	// attributes and calls this callback for the source RGBA color instead of
	// interpolating CpuRasterVertex::color.
	std::function<ShaderVec4(const CpuFragmentAttributes&, u32 x, u32 y)> fragment_shader;
};

struct CpuRasterResult
{
	bool valid = false;
	u32 width = 0;
	u32 height = 0;
	// Row-major RGBA8, with the first row at the top of the image.
	std::vector<u8> rgba8;
	std::vector<float> depth;
	std::vector<u8> stencil;
	u64 covered_pixels = 0;
	u32 input_triangles = 0;
	u32 clipped_triangles = 0;
	u32 discarded_triangles = 0;
	std::vector<std::string> errors;
};

// Deterministic CPU reference path for independent triangle lists. Vertices
// are clipped against the six homogeneous OpenGL clip planes (-w..w), mapped
// through an optional viewport transform, rasterized at pixel centers with a
// top-left edge rule, and smoothly interpolated. When a fragment shader
// callback is supplied, per-pixel fragment attributes are interpolated and
// evaluated per coverage sample instead of interpolating the vertex color.
// Optional depth, stencil, and blend state is applied before the RGBA8
// reference image is written. Culling and guest render-target packing remain
// outside this slice. The RSX clip depth interval is 0..w; x and y are -w..w. RPCS3's OpenGL path maps the RSX
// depth interval to OpenGL's -w..w before drawing.
CpuRasterResult rasterize_triangle_list(std::span<const CpuRasterVertex> vertices,
                                        const CpuRasterConfig& config);

// Quad list: every four consecutive vertices form one quad in GL_QUADS winding
// order, split into triangles (v0,v1,v2) and (v0,v2,v3) before the triangle
// path above.
CpuRasterResult rasterize_quad_list(std::span<const CpuRasterVertex> vertices, const CpuRasterConfig& config);

} // namespace cellforge::rsx
