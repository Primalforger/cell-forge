#pragma once

#include "shader_interpreter.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cellforge::rsx {

struct CpuRasterVertex
{
	// Homogeneous clip-space position, before perspective divide.
	ShaderVec4 position{};
	// Smoothly interpolated, perspective-correct RGBA color.
	ShaderVec4 color{};
};

struct CpuScissorRect
{
	u32 x = 0;
	u32 y = 0;
	u32 width = 0;
	u32 height = 0;
};

struct CpuRasterConfig
{
	u32 width = 0;
	u32 height = 0;
	std::array<u8, 4> clear_rgba{0, 0, 0, 0};
	// If absent, the full target is used. The rectangle is clipped to target
	// bounds; arithmetic is checked before the pixel buffer is allocated.
	std::optional<CpuScissorRect> scissor;
	// False performs the same clipping and coverage count without allocating or
	// writing the RGBA buffer. Useful when searching draw streams for coverage.
	bool produce_pixels = true;
};

struct CpuRasterResult
{
	bool valid = false;
	u32 width = 0;
	u32 height = 0;
	// Row-major RGBA8, with the first row at the top of the image.
	std::vector<u8> rgba8;
	u64 covered_pixels = 0;
	u32 input_triangles = 0;
	u32 clipped_triangles = 0;
	u32 discarded_triangles = 0;
	std::vector<std::string> errors;
};

// Deterministic CPU reference path for independent triangle lists. Vertices
// are clipped against the six homogeneous OpenGL clip planes (-w..w), mapped
// to a top-left-origin viewport, rasterized at pixel centers with a top-left
// edge rule, and smoothly interpolated. Culling, depth, blending, and guest
// render-target packing are outside this slice; output is an RGBA8 reference
// image. The RSX clip depth interval is 0..w; x and y are -w..w. RPCS3's
// OpenGL path maps the RSX depth interval to OpenGL's -w..w before drawing.
CpuRasterResult rasterize_triangle_list(std::span<const CpuRasterVertex> vertices,
                                        const CpuRasterConfig& config);

} // namespace cellforge::rsx
