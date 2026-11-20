#include "cpu_rasterizer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace cellforge::rsx {
namespace {

using s64 = std::int64_t;

constexpr u32 kMaximumDimension = 8192;
constexpr u64 kMaximumPixels = 16ull * 1024ull * 1024ull;
constexpr u32 kMaximumInputTriangles = 1u << 20;
constexpr double kMinimumW = 1e-12;

double plane_distance(const CpuRasterVertex& vertex, u32 plane)
{
	const double x = vertex.position[0];
	const double y = vertex.position[1];
	const double z = vertex.position[2];
	const double w = vertex.position[3];
	switch (plane)
	{
	case 0: return x + w;
	case 1: return w - x;
	case 2: return y + w;
	case 3: return w - y;
	case 4: return z + w;
	default: return w - z;
	}
}

CpuRasterVertex interpolate(const CpuRasterVertex& a, const CpuRasterVertex& b, double t)
{
	CpuRasterVertex out;
	for (u32 i = 0; i < 4; ++i)
	{
		out.position[i] = static_cast<float>(a.position[i] + (b.position[i] - a.position[i]) * t);
		out.color[i] = static_cast<float>(a.color[i] + (b.color[i] - a.color[i]) * t);
	}
	out.attributes.valid = a.attributes.valid | b.attributes.valid;
	for (u32 attribute = 0; attribute < out.attributes.values.size(); ++attribute)
	{
		if (!out.attributes.valid.test(attribute)) continue;
		for (u32 component = 0; component < 4; ++component)
		{
			out.attributes.values[attribute][component] = static_cast<float>(
			    a.attributes.values[attribute][component] +
			    (b.attributes.values[attribute][component] - a.attributes.values[attribute][component]) * t);
		}
	}
	return out;
}

std::vector<CpuRasterVertex> clip_triangle(const std::array<CpuRasterVertex, 3>& triangle)
{
	std::vector<CpuRasterVertex> polygon(triangle.begin(), triangle.end());
	for (u32 plane = 0; plane < 6 && !polygon.empty(); ++plane)
	{
		std::vector<CpuRasterVertex> clipped;
		clipped.reserve(polygon.size() + 1);
		CpuRasterVertex previous = polygon.back();
		double previous_distance = plane_distance(previous, plane);
		bool previous_inside = previous_distance >= 0.0;
		for (const CpuRasterVertex& current : polygon)
		{
			const double current_distance = plane_distance(current, plane);
			const bool current_inside = current_distance >= 0.0;
			if (current_inside != previous_inside)
			{
				const double denominator = previous_distance - current_distance;
				if (denominator != 0.0)
				{
					const double t = previous_distance / denominator;
					clipped.push_back(interpolate(previous, current, t));
				}
			}
			if (current_inside) clipped.push_back(current);
			previous = current;
			previous_distance = current_distance;
			previous_inside = current_inside;
		}
		polygon = std::move(clipped);
		if (polygon.size() > 12) return {};
	}
	return polygon;
}

struct ScreenVertex
{
	double x = 0;
	double y = 0;
	double z = 0;
	double inverse_w = 0;
	ShaderVec4 color{};
	CpuFragmentAttributes attributes{};
};

double edge(const ScreenVertex& a, const ScreenVertex& b, double x, double y)
{
	return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

bool is_top_left(const ScreenVertex& a, const ScreenVertex& b)
{
	const double dx = b.x - a.x;
	const double dy = b.y - a.y;
	return dy < 0.0 || (dy == 0.0 && dx > 0.0);
}

u8 to_unorm8(float value)
{
	if (!std::isfinite(value)) value = 0.f;
	const float bounded = std::clamp(value, 0.f, 1.f);
	return static_cast<u8>(std::lround(bounded * 255.f));
}

bool compare(CpuCompareFunction function, double lhs, double rhs)
{
	switch (function)
	{
	case CpuCompareFunction::never: return false;
	case CpuCompareFunction::less: return lhs < rhs;
	case CpuCompareFunction::equal: return lhs == rhs;
	case CpuCompareFunction::less_or_equal: return lhs <= rhs;
	case CpuCompareFunction::greater: return lhs > rhs;
	case CpuCompareFunction::not_equal: return lhs != rhs;
	case CpuCompareFunction::greater_or_equal: return lhs >= rhs;
	case CpuCompareFunction::always: return true;
	}
	return false;
}

u8 apply_stencil_operation(CpuStencilOperation operation, u8 current, u8 reference)
{
	switch (operation)
	{
	case CpuStencilOperation::keep: return current;
	case CpuStencilOperation::zero: return 0;
	case CpuStencilOperation::replace: return reference;
	case CpuStencilOperation::increment: return current == 0xff ? current : static_cast<u8>(current + 1);
	case CpuStencilOperation::decrement: return current == 0 ? current : static_cast<u8>(current - 1);
	case CpuStencilOperation::invert: return static_cast<u8>(~current);
	case CpuStencilOperation::increment_wrap: return static_cast<u8>(current + 1);
	case CpuStencilOperation::decrement_wrap: return static_cast<u8>(current - 1);
	}
	return current;
}

float blend_factor(CpuBlendFactor factor, u32 component, const ShaderVec4& source, const ShaderVec4& destination,
                  const std::array<float, 4>& constant)
{
	switch (factor)
	{
	case CpuBlendFactor::zero: return 0.f;
	case CpuBlendFactor::one: return 1.f;
	case CpuBlendFactor::source_color: return source[component];
	case CpuBlendFactor::one_minus_source_color: return 1.f - source[component];
	case CpuBlendFactor::destination_color: return destination[component];
	case CpuBlendFactor::one_minus_destination_color: return 1.f - destination[component];
	case CpuBlendFactor::source_alpha: return source[3];
	case CpuBlendFactor::one_minus_source_alpha: return 1.f - source[3];
	case CpuBlendFactor::destination_alpha: return destination[3];
	case CpuBlendFactor::one_minus_destination_alpha: return 1.f - destination[3];
	case CpuBlendFactor::source_alpha_saturate:
		return component == 3 ? 1.f : std::min(source[3], 1.f - destination[3]);
	case CpuBlendFactor::constant_color: return constant[component];
	case CpuBlendFactor::one_minus_constant_color: return 1.f - constant[component];
	case CpuBlendFactor::constant_alpha: return constant[3];
	case CpuBlendFactor::one_minus_constant_alpha: return 1.f - constant[3];
	}
	return 0.f;
}

float blend_equation(CpuBlendEquation equation, float source, float destination)
{
	switch (equation)
	{
	case CpuBlendEquation::add: return source + destination;
	case CpuBlendEquation::minimum: return std::min(source, destination);
	case CpuBlendEquation::maximum: return std::max(source, destination);
	case CpuBlendEquation::subtract: return source - destination;
	case CpuBlendEquation::reverse_subtract: return destination - source;
	case CpuBlendEquation::reverse_subtract_signed: return destination - source;
	case CpuBlendEquation::add_signed: return source + destination - 0.5f;
	case CpuBlendEquation::reverse_add_signed: return destination - source - 0.5f;
	}
	return source;
}

float blend_component(CpuBlendEquation equation, CpuBlendFactor source_factor, CpuBlendFactor destination_factor,
                      u32 component, const ShaderVec4& source, const ShaderVec4& destination,
                      const std::array<float, 4>& constant)
{
	if (equation == CpuBlendEquation::minimum || equation == CpuBlendEquation::maximum)
	{
		return blend_equation(equation, source[component], destination[component]);
	}
	return blend_equation(equation,
	                      source[component] * blend_factor(source_factor, component, source, destination, constant),
	                      destination[component] *
	                          blend_factor(destination_factor, component, source, destination, constant));
}

} // namespace

CpuRasterResult rasterize_triangle_list(std::span<const CpuRasterVertex> vertices,
                                        const CpuRasterConfig& config)
{
	CpuRasterResult out;
	out.width = config.width;
	out.height = config.height;
	if (config.width == 0 || config.height == 0 || config.width > kMaximumDimension ||
	    config.height > kMaximumDimension || static_cast<u64>(config.width) * config.height > kMaximumPixels)
	{
		out.errors.emplace_back("CPU raster target dimensions are zero or exceed the configured bound");
		return out;
	}
	if (vertices.size() % 3 != 0)
	{
		out.errors.emplace_back("triangle-list vertex count must be a multiple of three");
		return out;
	}
	const u64 triangle_count = vertices.size() / 3;
	if (triangle_count > kMaximumInputTriangles)
	{
		out.errors.emplace_back("triangle-list input exceeds the configured triangle bound");
		return out;
	}
	const u64 pixel_count = static_cast<u64>(config.width) * config.height;
	const u64 pixel_bytes = pixel_count * 4;
	if (pixel_bytes > std::numeric_limits<std::size_t>::max())
	{
		out.errors.emplace_back("CPU raster target byte size overflows the host size type");
		return out;
	}
	const bool depth_used = config.depth.test_enabled || config.depth.write_enabled;
	const bool stencil_used = config.stencil.enabled;
	if (config.produce_pixels)
	{
		out.rgba8.assign(static_cast<std::size_t>(pixel_bytes), 0);
	}
	if (depth_used)
	{
		out.depth.assign(static_cast<std::size_t>(pixel_count), 1.f);
	}
	if (stencil_used)
	{
		out.stencil.assign(static_cast<std::size_t>(pixel_count), 0);
	}
	out.input_triangles = static_cast<u32>(triangle_count);

	const auto clip_rect = [&](const std::optional<CpuScissorRect>& rect, u32& x, u32& y, u32& right, u32& bottom) {
		x = 0;
		y = 0;
		right = config.width;
		bottom = config.height;
		if (!rect) return;
		const u64 rect_right = static_cast<u64>(rect->x) + rect->width;
		const u64 rect_bottom = static_cast<u64>(rect->y) + rect->height;
		x = std::min(rect->x, config.width);
		y = std::min(rect->y, config.height);
		right = static_cast<u32>(std::min<u64>(rect_right, config.width));
		bottom = static_cast<u32>(std::min<u64>(rect_bottom, config.height));
	};

	u32 scissor_x = 0;
	u32 scissor_y = 0;
	u32 scissor_right = config.width;
	u32 scissor_bottom = config.height;
	clip_rect(config.scissor, scissor_x, scissor_y, scissor_right, scissor_bottom);

	u32 clear_x = 0;
	u32 clear_y = 0;
	u32 clear_right = config.width;
	u32 clear_bottom = config.height;
	clip_rect(config.clear_rect, clear_x, clear_y, clear_right, clear_bottom);

	for (u32 y = clear_y; y < clear_bottom; ++y)
	{
		for (u32 x = clear_x; x < clear_right; ++x)
		{
			const std::size_t pixel = static_cast<std::size_t>(y) * config.width + x;
			if (config.produce_pixels && config.clear_color_buffer)
			{
				for (u32 component = 0; component < 4; ++component)
				{
					if (config.clear_color_mask[component])
					{
						out.rgba8[pixel * 4 + component] = config.clear_rgba[component];
					}
				}
			}
			if (depth_used && config.clear_depth_buffer)
			{
				out.depth[pixel] = config.clear_depth;
			}
			if (stencil_used && config.clear_stencil_buffer)
			{
				out.stencil[pixel] = config.clear_stencil;
			}
		}
	}

	for (u32 triangle_index = 0; triangle_index < out.input_triangles; ++triangle_index)
	{
		std::array<CpuRasterVertex, 3> triangle{
			vertices[triangle_index * 3], vertices[triangle_index * 3 + 1], vertices[triangle_index * 3 + 2]};
		bool finite = true;
		for (const CpuRasterVertex& vertex : triangle)
		{
			for (float component : vertex.position) finite &= std::isfinite(component);
			for (float component : vertex.color) finite &= std::isfinite(component);
			if (config.fragment_shader)
			{
				for (u32 attribute = 0; attribute < vertex.attributes.values.size(); ++attribute)
				{
					if (!vertex.attributes.valid.test(attribute)) continue;
					for (float component : vertex.attributes.values[attribute])
					{
						finite &= std::isfinite(component);
					}
				}
			}
		}
		if (!finite)
		{
			out.errors.emplace_back("triangle contains a non-finite position or color component");
			return out;
		}

		const std::vector<CpuRasterVertex> polygon = clip_triangle(triangle);
		if (polygon.size() < 3)
		{
			++out.discarded_triangles;
			continue;
		}
		out.clipped_triangles += static_cast<u32>(polygon.size() - 2);
		for (std::size_t fan = 1; fan + 1 < polygon.size(); ++fan)
		{
			std::array<CpuRasterVertex, 3> clipped{polygon[0], polygon[fan], polygon[fan + 1]};
			std::array<ScreenVertex, 3> screen{};
			bool valid_w = true;
			for (u32 i = 0; i < 3; ++i)
			{
				const double w = clipped[i].position[3];
				if (!(w > kMinimumW))
				{
					valid_w = false;
					break;
				}
				const double ndc_x = clipped[i].position[0] / w;
				const double ndc_y = clipped[i].position[1] / w;
				const double ndc_z = clipped[i].position[2] / w;
				if (config.viewport)
				{
					screen[i].x = ndc_x * config.viewport->scale[0] + config.viewport->offset[0];
					screen[i].y = ndc_y * config.viewport->scale[1] + config.viewport->offset[1];
					screen[i].z = ndc_z * config.viewport->scale[2] + config.viewport->offset[2];
				}
				else
				{
					screen[i].x = (ndc_x * 0.5 + 0.5) * config.width;
					screen[i].y = (0.5 - ndc_y * 0.5) * config.height;
					screen[i].z = ndc_z;
				}
				screen[i].inverse_w = 1.0 / w;
				screen[i].color = clipped[i].color;
				screen[i].attributes = clipped[i].attributes;
			}
			if (!valid_w)
			{
				++out.discarded_triangles;
				continue;
			}

			double area = edge(screen[0], screen[1], screen[2].x, screen[2].y);
			if (area == 0.0) continue;
			const bool back_facing = area < 0.0;
			if (area < 0.0)
			{
				std::swap(screen[1], screen[2]);
				area = -area;
			}
			const CpuStencilFaceState& stencil_face =
			    config.stencil.two_sided && back_facing ? config.stencil.back : config.stencil.front;

			const double min_x = std::min({screen[0].x, screen[1].x, screen[2].x});
			const double max_x = std::max({screen[0].x, screen[1].x, screen[2].x});
			const double min_y = std::min({screen[0].y, screen[1].y, screen[2].y});
			const double max_y = std::max({screen[0].y, screen[1].y, screen[2].y});
			const s64 start_x = std::max<s64>(scissor_x, static_cast<s64>(std::floor(min_x)));
			const s64 end_x = std::min<s64>(scissor_right, static_cast<s64>(std::ceil(max_x)));
			const s64 start_y = std::max<s64>(scissor_y, static_cast<s64>(std::floor(min_y)));
			const s64 end_y = std::min<s64>(scissor_bottom, static_cast<s64>(std::ceil(max_y)));
			if (start_x >= end_x || start_y >= end_y) continue;

			const bool edge0_top_left = is_top_left(screen[1], screen[2]);
			const bool edge1_top_left = is_top_left(screen[2], screen[0]);
			const bool edge2_top_left = is_top_left(screen[0], screen[1]);
			for (s64 y = start_y; y < end_y; ++y)
			{
				for (s64 x = start_x; x < end_x; ++x)
				{
					const double px = static_cast<double>(x) + 0.5;
					const double py = static_cast<double>(y) + 0.5;
					const double e0 = edge(screen[1], screen[2], px, py);
					const double e1 = edge(screen[2], screen[0], px, py);
					const double e2 = edge(screen[0], screen[1], px, py);
					if ((e0 < 0.0 || (e0 == 0.0 && !edge0_top_left)) ||
					    (e1 < 0.0 || (e1 == 0.0 && !edge1_top_left)) ||
					    (e2 < 0.0 || (e2 == 0.0 && !edge2_top_left)))
					{
						continue;
					}

					const double b0 = e0 / area;
					const double b1 = e1 / area;
					const double b2 = e2 / area;
					const double q0 = b0 * screen[0].inverse_w;
					const double q1 = b1 * screen[1].inverse_w;
					const double q2 = b2 * screen[2].inverse_w;
					const double qsum = q0 + q1 + q2;
					if (!(qsum > 0.0)) continue;

					const std::size_t pixel_index = static_cast<std::size_t>(y) * config.width +
					                                static_cast<std::size_t>(x);
					const std::size_t color_offset = pixel_index * 4;
					const double depth_value =
					    b0 * screen[0].z + b1 * screen[1].z + b2 * screen[2].z;

					if (stencil_used)
					{
						const u8 function_mask = config.stencil.read_mask;
						if (!compare(stencil_face.function,
						             out.stencil[pixel_index] & function_mask,
						             config.stencil.reference & function_mask))
						{
							const u8 current = out.stencil[pixel_index];
							const u8 next = apply_stencil_operation(
							    stencil_face.fail, current, config.stencil.reference);
							const u8 write_mask = config.stencil.write_mask;
							out.stencil[pixel_index] =
							    static_cast<u8>((current & static_cast<u8>(~write_mask)) | (next & write_mask));
							continue;
						}
					}

					bool depth_pass = true;
					if (config.depth.test_enabled)
					{
						if (config.depth.bounds_test_enabled &&
						    (depth_value < config.depth.bounds_min || depth_value > config.depth.bounds_max))
						{
							depth_pass = false;
						}
						else
						{
							depth_pass = compare(config.depth.function, depth_value, out.depth[pixel_index]);
						}
					}
					if (!depth_pass)
					{
						if (stencil_used)
						{
							const u8 current = out.stencil[pixel_index];
							const u8 next = apply_stencil_operation(
							    stencil_face.zfail, current, config.stencil.reference);
							const u8 write_mask = config.stencil.write_mask;
							out.stencil[pixel_index] =
							    static_cast<u8>((current & static_cast<u8>(~write_mask)) | (next & write_mask));
						}
						continue;
					}
					if (stencil_used)
					{
						const u8 current = out.stencil[pixel_index];
						const u8 next = apply_stencil_operation(
						    stencil_face.zpass, current, config.stencil.reference);
						const u8 write_mask = config.stencil.write_mask;
						out.stencil[pixel_index] =
						    static_cast<u8>((current & static_cast<u8>(~write_mask)) | (next & write_mask));
					}
					if (config.depth.test_enabled && config.depth.write_enabled)
					{
						out.depth[pixel_index] = static_cast<float>(depth_value);
					}

					if (config.produce_pixels)
					{
						ShaderVec4 source{};
						if (config.fragment_shader)
						{
							CpuFragmentAttributes attributes;
							attributes.valid = screen[0].attributes.valid | screen[1].attributes.valid |
							                   screen[2].attributes.valid;
							for (u32 attribute = 0; attribute < attributes.values.size(); ++attribute)
							{
								if (!attributes.valid.test(attribute)) continue;
								for (u32 component = 0; component < 4; ++component)
								{
									const double interpolated =
									    (q0 * screen[0].attributes.values[attribute][component] +
									     q1 * screen[1].attributes.values[attribute][component] +
									     q2 * screen[2].attributes.values[attribute][component]) /
									    qsum;
									attributes.values[attribute][component] = static_cast<float>(interpolated);
								}
							}
							attributes.values[0] = {static_cast<float>(px), static_cast<float>(py),
							                        static_cast<float>(depth_value),
							                        static_cast<float>(qsum)};
							attributes.valid.set(0);
							source = config.fragment_shader(attributes, static_cast<u32>(x),
							                                static_cast<u32>(y));
						}
						else
						{
							for (u32 component = 0; component < 4; ++component)
							{
								const double interpolated =
								    (q0 * screen[0].color[component] + q1 * screen[1].color[component] +
								     q2 * screen[2].color[component]) / qsum;
								source[component] = static_cast<float>(interpolated);
							}
						}
						ShaderVec4 final = source;
						if (config.blend.enabled)
						{
							const ShaderVec4 destination{
							    static_cast<float>(out.rgba8[color_offset + 0]) / 255.f,
							    static_cast<float>(out.rgba8[color_offset + 1]) / 255.f,
							    static_cast<float>(out.rgba8[color_offset + 2]) / 255.f,
							    static_cast<float>(out.rgba8[color_offset + 3]) / 255.f};
							for (u32 component = 0; component < 3; ++component)
							{
								final[component] = blend_component(
								    config.blend.equation_rgb, config.blend.source_rgb,
								    config.blend.destination_rgb, component, source, destination,
								    config.blend.constant);
							}
							final[3] = blend_component(
							    config.blend.equation_alpha, config.blend.source_alpha,
							    config.blend.destination_alpha, 3, source, destination,
							    config.blend.constant);
						}
						for (u32 component = 0; component < 4; ++component)
						{
							if (config.blend.write_mask[component])
							{
								out.rgba8[color_offset + component] = to_unorm8(final[component]);
							}
						}
					}
					++out.covered_pixels;
				}
			}
		}
	}
	out.valid = true;
	return out;
}

CpuRasterResult rasterize_quad_list(std::span<const CpuRasterVertex> vertices,
                                    const CpuRasterConfig& config)
{
	CpuRasterResult out;
	out.width = config.width;
	out.height = config.height;
	if (vertices.size() % 4 != 0)
	{
		out.errors.emplace_back("quad-list vertex count must be a multiple of four");
		return out;
	}
	std::vector<CpuRasterVertex> triangles;
	triangles.reserve(vertices.size() / 4 * 6);
	for (std::size_t i = 0; i + 3 < vertices.size(); i += 4)
	{
		triangles.push_back(vertices[i + 0]);
		triangles.push_back(vertices[i + 1]);
		triangles.push_back(vertices[i + 2]);
		triangles.push_back(vertices[i + 0]);
		triangles.push_back(vertices[i + 2]);
		triangles.push_back(vertices[i + 3]);
	}
	return rasterize_triangle_list(triangles, config);
}

} // namespace cellforge::rsx
