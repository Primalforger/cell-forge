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
	case 4: return z;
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
	double inverse_w = 0;
	ShaderVec4 color{};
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
	const u64 pixel_bytes = static_cast<u64>(config.width) * config.height * 4;
	if (pixel_bytes > std::numeric_limits<std::size_t>::max())
	{
		out.errors.emplace_back("CPU raster target byte size overflows the host size type");
		return out;
	}
	if (config.produce_pixels)
	{
		out.rgba8.resize(static_cast<std::size_t>(pixel_bytes));
		for (std::size_t offset = 0; offset < out.rgba8.size(); offset += 4)
		{
			std::copy(config.clear_rgba.begin(), config.clear_rgba.end(), out.rgba8.begin() + offset);
		}
	}
	out.input_triangles = static_cast<u32>(triangle_count);

	u32 scissor_x = 0;
	u32 scissor_y = 0;
	u32 scissor_right = config.width;
	u32 scissor_bottom = config.height;
	if (config.scissor)
	{
		const auto& rect = *config.scissor;
		const u64 right = static_cast<u64>(rect.x) + rect.width;
		const u64 bottom = static_cast<u64>(rect.y) + rect.height;
		scissor_x = std::min(rect.x, config.width);
		scissor_y = std::min(rect.y, config.height);
		scissor_right = static_cast<u32>(std::min<u64>(right, config.width));
		scissor_bottom = static_cast<u32>(std::min<u64>(bottom, config.height));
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
				screen[i].x = (ndc_x * 0.5 + 0.5) * config.width;
				screen[i].y = (0.5 - ndc_y * 0.5) * config.height;
				screen[i].inverse_w = 1.0 / w;
				screen[i].color = clipped[i].color;
			}
			if (!valid_w)
			{
				++out.discarded_triangles;
				continue;
			}

			double area = edge(screen[0], screen[1], screen[2].x, screen[2].y);
			if (area == 0.0) continue;
			if (area < 0.0)
			{
				std::swap(screen[1], screen[2]);
				area = -area;
			}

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

					if (config.produce_pixels)
					{
						const std::size_t pixel = (static_cast<std::size_t>(y) * config.width +
						                           static_cast<std::size_t>(x)) * 4;
						for (u32 component = 0; component < 4; ++component)
						{
							const double interpolated =
							    (q0 * screen[0].color[component] + q1 * screen[1].color[component] +
							     q2 * screen[2].color[component]) / qsum;
							out.rgba8[pixel + component] = to_unorm8(static_cast<float>(interpolated));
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

} // namespace cellforge::rsx
