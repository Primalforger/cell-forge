#include "shader_capture.h"
#include "fragment_program_decoder.h"
#include "texture.h"
#include "vertex_program_decoder.h"
#include "shader_interpreter.h"

#include <algorithm>
#include <bit>
#include <sstream>

namespace cellforge::rsx {
namespace {

constexpr u32 kRegShaderProgram = 0x08e4;
constexpr u32 kRegTransformProgram = 0x0b80;
constexpr u32 kRegTransformProgramLoad = 0x1e9c;
constexpr u32 kRegTransformProgramStart = 0x1ea0;
constexpr u32 kRegTransformConstantLoad = 0x1efc;
constexpr u32 kRegTransformConstant = 0x1f00;
constexpr u32 kRegVertexInputMask = 0x1ff0;
constexpr u32 kRegVertexOutputMask = 0x1ff4;
constexpr u32 kRegShaderControl = 0x1d60;
constexpr u32 kRegSurfaceClipHorizontal = 0x0200;
constexpr u32 kRegSurfaceClipVertical = 0x0204;
constexpr u32 kRegSurfaceFormat = 0x0208;
constexpr u32 kRegSurfacePitchA = 0x020c;
constexpr u32 kRegSurfaceColorAOffset = 0x0210;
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

const char* input_attribute_name(u32 index)
{
	static constexpr const char* names[] = {
		"position", "weight", "normal", "diffuse_color", "specular_color", "fog",
		"point_size", "in_7", "texcoord0", "texcoord1", "texcoord2", "texcoord3",
		"texcoord4", "texcoord5", "texcoord6", "texcoord7",
	};
	return index < std::size(names) ? names[index] : "unknown";
}

const char* output_attribute_name(u32 index)
{
	static constexpr const char* names[] = {
		"diffuse_color", "specular_color", "back_diffuse_color", "back_specular_color",
		"fog", "point_size", "clip_distance0", "clip_distance1", "clip_distance2",
		"clip_distance3", "clip_distance4", "clip_distance5", "texcoord8", "texcoord9",
		"texcoord0", "texcoord1", "texcoord2", "texcoord3", "texcoord4", "texcoord5",
		"texcoord6", "texcoord7",
	};
	return index < std::size(names) ? names[index] : "unknown";
}

const char* primitive_name(PrimitiveType type)
{
	switch (type)
	{
	case PrimitiveType::points: return "points";
	case PrimitiveType::lines: return "lines";
	case PrimitiveType::line_loop: return "line_loop";
	case PrimitiveType::line_strip: return "line_strip";
	case PrimitiveType::triangles: return "triangles";
	case PrimitiveType::triangle_strip: return "triangle_strip";
	case PrimitiveType::triangle_fan: return "triangle_fan";
	case PrimitiveType::quads: return "quads";
	case PrimitiveType::quad_strip: return "quad_strip";
	case PrimitiveType::polygon: return "polygon";
	}
	return "unknown";
}

const char* draw_command_name(DrawCommand command)
{
	switch (command)
	{
	case DrawCommand::none: return "none";
	case DrawCommand::array: return "array";
	case DrawCommand::inlined_array: return "inlined_array";
	case DrawCommand::indexed: return "indexed";
	}
	return "unknown";
}

const char* surface_color_format_name(u32 format)
{
	switch (format)
	{
	case 1: return "X1R5G5B5_Z1R5G5B5";
	case 2: return "X1R5G5B5_O1R5G5B5";
	case 3: return "R5G6B5";
	case 4: return "X8R8G8B8_Z8R8G8B8";
	case 5: return "X8R8G8B8_O8R8G8B8";
	case 8: return "A8R8G8B8";
	case 9: return "B8";
	case 10: return "G8B8";
	case 11: return "F_W16Z16Y16X16";
	case 12: return "F_W32Z32Y32X32";
	case 13: return "F_X32";
	case 14: return "X8B8G8R8_Z8B8G8R8";
	case 15: return "X8B8G8R8_O8B8G8R8";
	case 16: return "A8B8G8R8";
	default: return "unknown";
	}
}

const char* texture_dimension_name(u32 dimension)
{
	switch (dimension)
	{
	case 1: return "1D";
	case 2: return "2D";
	case 3: return "3D";
	default: return "unknown";
	}
}

u32 read_host_word(const u8* p)
{
	return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24);
}

bool fragment_instruction_has_constant(const u8* p)
{
	const u32 source0 = read_host_word(p + 4);
	const u32 source1 = read_host_word(p + 8);
	const u32 source2 = read_host_word(p + 12);
	const u64 masked = (static_cast<u64>(source1) | (static_cast<u64>(source2) << 32)) & 0x30000000300ull;
	return (source0 & 0x300u) == 0x200u || static_cast<u32>(masked) == 0x200u ||
	       static_cast<u32>(masked >> 32) == 0x200u;
}

} // namespace

void ShaderCapture::observe(const RegisterPair& pair)
{
	if (pair.reg > 0xffffu)
	{
		return;
	}
	pipeline_state_.observe(pair);
	if (captured_)
	{
		const u32 method = pair.reg;
		const u32 packet_method = pair.packet_start_reg;
		const auto in_range = [](u32 value, u32 start, u32 end) { return value >= start && value < end; };
		bool changed = false;
		if (method == kRegShaderProgram) changed = pair.value != fragment_program_value_;
		else if (method == kRegShaderControl) changed = pair.value != shader_control_;
		else if (method == kRegTransformProgramLoad) changed = pair.value != transform_program_load_;
		else if (method == kRegTransformProgramStart) changed = pair.value != transform_program_start_;
		else if (method == kRegTransformConstantLoad) changed = pair.value != transform_constant_load_;
		else if (method == kRegVertexInputMask) changed = pair.value != input_mask_;
		else if (method == kRegVertexOutputMask) changed = pair.value != output_mask_;
		else if (in_range(method, kRegTransformConstant, kRegTransformConstant + 0x80))
		{
			const u32 relative = method - kRegTransformConstant;
			const u32 id = transform_constant_load_ + relative / 16;
			const u32 component = (relative / 4) % 4;
			const u64 index = static_cast<u64>(id) * 4 + component;
			changed = index >= constants_.size() || !constants_valid_.test(index) || constants_[index] != pair.value;
		}
		else if (in_range(packet_method, kRegTransformProgram, kRegTransformProgram + 0x80))
		{
			const u32 method_index = (packet_method - kRegTransformProgram) / 4;
			const u64 first_word = static_cast<u64>(transform_program_load_) * 4 + method_index % 4;
			const u64 index = first_word + pair.packet_index;
			changed = index >= vertex_program_.size() || !vertex_program_valid_.test(index) ||
			          vertex_program_[index] != pair.value;
		}
		else if (method == kRegSurfaceClipHorizontal) changed = pair.value != surface_clip_horizontal_;
		else if (method == kRegSurfaceClipVertical) changed = pair.value != surface_clip_vertical_;
		else if (method == kRegSurfaceFormat) changed = pair.value != surface_format_;
		else if (method == kRegSurfacePitchA) changed = pair.value != surface_pitch_a_;
		else if (method == kRegSurfaceColorAOffset) changed = pair.value != surface_color_a_offset_;
		else if (method == kRegScissorHorizontal) changed = pair.value != scissor_horizontal_;
		else if (method == kRegScissorVertical) changed = pair.value != scissor_vertical_;
		else if (in_range(method, kRegViewportOffset, kRegViewportOffset + 16))
			changed = viewport_offset_[(method - kRegViewportOffset) / 4] != pair.value;
		else if (in_range(method, kRegViewportScale, kRegViewportScale + 16))
			changed = viewport_scale_[(method - kRegViewportScale) / 4] != pair.value;
		if (changed && !post_capture_shader_mutation_)
		{
			post_capture_mutation_method_ = method;
			post_capture_mutation_packet_method_ = packet_method;
		}
		post_capture_shader_mutation_ |= changed;
		if (!track_after_capture_)
		{
			return;
		}
	}
	if (pair.reg >= kRegTransformConstant && pair.reg < kRegTransformConstant + 0x80)
	{
		++constant_method_writes_;
		const u32 relative = pair.reg - kRegTransformConstant;
		const u32 constant_id = transform_constant_load_ + relative / 16;
		const u32 component = (relative / 4) % 4;
		const u64 word_index = static_cast<u64>(constant_id) * 4 + component;
		if (word_index < kTransformConstantWords)
		{
			constants_[word_index] = pair.value;
			constants_valid_.set(word_index);
		}
		else
		{
			malformed_ = true;
		}
	}

	if (pair.reg == kRegTransformProgramLoad)
	{
		transform_program_load_ = pair.value;
	}
	else if (pair.reg == kRegTransformProgramStart)
	{
		transform_program_start_ = pair.value;
		saw_transform_start_ = true;
	}
	else if (pair.reg == kRegTransformConstantLoad)
	{
		transform_constant_load_ = pair.value;
		saw_constant_load_ = true;
		++constant_load_writes_;
		if (constant_load_values_count_ < constant_load_values_.size())
		{
			constant_load_values_[constant_load_values_count_++] = pair.value;
		}
	}
	else if (pair.reg == kRegShaderProgram)
	{
		fragment_program_value_ = pair.value;
		saw_fragment_program_ = true;
	}
	else if (pair.reg == kRegShaderControl)
	{
		shader_control_ = pair.value;
		saw_shader_control_ = true;
	}
	else if (pair.reg == kRegVertexInputMask)
	{
		input_mask_ = pair.value;
		saw_input_mask_ = true;
	}
	else if (pair.reg == kRegVertexOutputMask)
	{
		output_mask_ = pair.value;
		saw_output_mask_ = true;
	}
	else if (pair.reg == kRegSurfaceClipHorizontal)
	{
		surface_clip_horizontal_ = pair.value;
		saw_surface_clip_horizontal_ = true;
	}
	else if (pair.reg == kRegSurfaceClipVertical)
	{
		surface_clip_vertical_ = pair.value;
		saw_surface_clip_vertical_ = true;
	}
	else if (pair.reg == kRegSurfaceFormat)
	{
		surface_format_ = pair.value;
		saw_surface_format_ = true;
	}
	else if (pair.reg == kRegSurfacePitchA)
	{
		surface_pitch_a_ = pair.value;
		saw_surface_pitch_a_ = true;
	}
	else if (pair.reg == kRegSurfaceColorAOffset)
	{
		surface_color_a_offset_ = pair.value;
		saw_surface_color_a_offset_ = true;
	}
	else if (pair.reg == kRegScissorHorizontal)
	{
		scissor_horizontal_ = pair.value;
		saw_scissor_horizontal_ = true;
	}
	else if (pair.reg == kRegScissorVertical)
	{
		scissor_vertical_ = pair.value;
		saw_scissor_vertical_ = true;
	}
	else if (pair.reg == kRegViewportHorizontal)
	{
		viewport_horizontal_ = pair.value;
		saw_viewport_horizontal_ = true;
	}
	else if (pair.reg == kRegViewportVertical)
	{
		viewport_vertical_ = pair.value;
		saw_viewport_vertical_ = true;
	}
	else if (pair.reg >= kRegViewportOffset && pair.reg < kRegViewportOffset + 16 && (pair.reg & 3u) == 0)
	{
		const u32 index = (pair.reg - kRegViewportOffset) / 4;
		viewport_offset_[index] = pair.value;
		saw_viewport_offset_[index] = true;
	}
	else if (pair.reg >= kRegViewportScale && pair.reg < kRegViewportScale + 16 && (pair.reg & 3u) == 0)
	{
		const u32 index = (pair.reg - kRegViewportScale) / 4;
		viewport_scale_[index] = pair.value;
		saw_viewport_scale_[index] = true;
	}

	if (pair.packet_count == 0 || pair.packet_index >= pair.packet_count)
	{
		return;
	}

	if (pair.packet_start_reg >= kRegTransformProgram && pair.packet_start_reg < kRegTransformProgram + 0x80)
	{
		const u32 method_index = (pair.packet_start_reg - kRegTransformProgram) / 4;
		const u64 first_word = static_cast<u64>(transform_program_load_) * 4 + method_index % 4;
		const u64 word_index = first_word + pair.packet_index;
		if (word_index >= kVertexProgramWords)
		{
			malformed_ = true;
		}
		else
		{
			vertex_program_[word_index] = pair.value;
			vertex_program_valid_.set(word_index);
			vertex_program_words_ = std::max(vertex_program_words_, static_cast<u32>(word_index + 1));
		}
		if (pair.packet_index + 1 == pair.packet_count)
		{
			transform_program_load_ += (pair.packet_count + method_index % 4) / 4;
		}
	}

}

bool ShaderCapture::tracks_pair(const RegisterPair& pair)
{
	const u32 method = pair.reg;
	const u32 packet_method = pair.packet_start_reg;
	return method == kRegShaderProgram || method == kRegShaderControl ||
	       method == kRegTransformProgramLoad || method == kRegTransformProgramStart ||
	       method == kRegTransformConstantLoad || method == kRegVertexInputMask ||
	       method == kRegVertexOutputMask ||
	       (method >= kRegTransformConstant && method < kRegTransformConstant + 0x80) ||
	       (packet_method >= kRegTransformProgram && packet_method < kRegTransformProgram + 0x80) ||
	       method == kRegSurfaceClipHorizontal || method == kRegSurfaceClipVertical ||
	       method == kRegSurfaceFormat || method == kRegSurfacePitchA ||
	       method == kRegSurfaceColorAOffset || method == kRegScissorHorizontal ||
	       method == kRegScissorVertical ||
	       (method >= kRegViewportOffset && method < kRegViewportOffset + 16) ||
	       (method >= kRegViewportScale && method < kRegViewportScale + 16) ||
	       (method >= kRegTextureOffset && method < kRegTextureOffset + kTextureUnitCount * kTextureUnitStride) ||
	       (method >= kRegTextureControl3 && method < kRegTextureControl3 + kTextureUnitCount);
}

bool ShaderCapture::shader_state_semantics_unchanged() const
{
	const auto current_program = decode_vertex_program(
	    std::span<const u32>(vertex_program_.data(), vertex_program_words_), transform_program_start_);
	const auto previous_program = decode_vertex_program(
	    std::span<const u32>(snapshot_vertex_program_.data(), snapshot_vertex_program_words_),
	    snapshot_transform_program_start_);
	return current_program.valid && previous_program.valid &&
	       vertex_program_ir_json(current_program) == vertex_program_ir_json(previous_program) &&
	       constants_ == snapshot_constants_ && constants_valid_ == snapshot_constants_valid_ &&
	       fragment_bytes_ == snapshot_fragment_bytes_ &&
	       std::equal(fragment_program_.begin(), fragment_program_.begin() + fragment_bytes_,
	                  snapshot_fragment_program_.begin()) &&
	       fragment_program_value_ == snapshot_fragment_program_value_ &&
	       shader_control_ == snapshot_shader_control_ &&
	       transform_program_start_ == snapshot_transform_program_start_ &&
	       input_mask_ == snapshot_input_mask_ && output_mask_ == snapshot_output_mask_ &&
	       surface_clip_horizontal_ == snapshot_surface_clip_horizontal_ &&
	       surface_clip_vertical_ == snapshot_surface_clip_vertical_ &&
	       surface_format_ == snapshot_surface_format_ && surface_pitch_a_ == snapshot_surface_pitch_a_ &&
	       surface_color_a_offset_ == snapshot_surface_color_a_offset_ &&
	       scissor_horizontal_ == snapshot_scissor_horizontal_ &&
	       scissor_vertical_ == snapshot_scissor_vertical_ &&
	       viewport_horizontal_ == snapshot_viewport_horizontal_ &&
	       viewport_vertical_ == snapshot_viewport_vertical_ &&
	       viewport_offset_ == snapshot_viewport_offset_ && viewport_scale_ == snapshot_viewport_scale_;
}

void ShaderCapture::reset_draw_snapshot()
{
	captured_ = false;
	track_after_capture_ = true;
	saw_first_draw_ = false;
	first_primitive_ = PrimitiveType::points;
	first_draw_command_ = DrawCommand::none;
	first_draw_range_count_ = 0;
	first_draw_vertex_count_ = 0;
	attempted_first_vertex_inputs_ = false;
	first_vertex_input_mask_ = 0;
	first_vertex_inputs_.clear();
	first_cpu_frame_ = {};
	first_cpu_clip_positions_.clear();
	first_cpu_frame_status_ = "not_attempted";
	visible_candidate_frame_ = {};
	visible_candidate_clip_positions_.clear();
	visible_candidate_status_ = "not_found";
	visible_candidate_capture_json_.clear();
	visible_candidate_draw_index_ = 0;
	candidate_draw_index_ = 0;
	candidate_attempts_ = 0;
	post_capture_shader_mutation_ = false;
	post_capture_mutation_method_ = 0xffffffffu;
	post_capture_mutation_packet_method_ = 0xffffffffu;
	fragment_bytes_ = 0;
	fragment_complete_ = false;
	json_.clear();
}

void ShaderCapture::capture_first_draw(const AddressContext& context, const DrawCall* first_draw, bool defer_json)
{
	if (captured_)
	{
		return;
	}
	captured_ = true;
	capture_context_ = context;
	if (first_draw)
	{
		saw_first_draw_ = true;
		first_primitive_ = first_draw->primitive;
		first_draw_command_ = first_draw->command;
		first_draw_range_count_ = static_cast<u32>(first_draw->ranges.size());
		for (const DrawRange& range : first_draw->ranges)
		{
			first_draw_vertex_count_ += range.count;
		}
	}

	const u32 location_code = fragment_program_value_ & 3u;
	if (saw_fragment_program_ && location_code >= 1 && location_code <= 2 && context.read_bytes)
	{
		const MemoryLocation location = location_code == 1 ? MemoryLocation::local : MemoryLocation::main;
		const u32 offset = fragment_program_value_ & ~3u;
		const auto address = resolve_address(offset, location, 16, context);
		if (address && *address <= 0xffffffffu - kMaxFragmentBytes)
		{
			for (u32 pos = 0; pos + 16 <= kMaxFragmentBytes;)
			{
				if (!context.read_bytes(*address + pos, 16, fragment_program_.data() + pos))
				{
					break;
				}
				fragment_bytes_ = pos + 16;
				const bool has_constant = fragment_instruction_has_constant(fragment_program_.data() + pos);
				const u32 instruction = read_host_word(fragment_program_.data() + pos);
				if (has_constant)
				{
					if (pos + 32 > kMaxFragmentBytes ||
					    !context.read_bytes(*address + pos + 16, 16, fragment_program_.data() + pos + 16))
					{
						break;
					}
					fragment_bytes_ = pos + 32;
				}
				if ((instruction & 0x100u) != 0)
				{
					fragment_complete_ = true;
					break;
				}
				pos += has_constant ? 32u : 16u;
				if (pos + 16 > kMaxFragmentBytes)
				{
					break;
				}
			}
		}
	}
	snapshot_vertex_program_ = vertex_program_;
	snapshot_vertex_program_valid_ = vertex_program_valid_;
	snapshot_vertex_program_words_ = vertex_program_words_;
	snapshot_constants_ = constants_;
	snapshot_constants_valid_ = constants_valid_;
	snapshot_fragment_program_ = fragment_program_;
	snapshot_fragment_bytes_ = fragment_bytes_;
	snapshot_fragment_program_value_ = fragment_program_value_;
	snapshot_shader_control_ = shader_control_;
	snapshot_transform_program_start_ = transform_program_start_;
	snapshot_input_mask_ = input_mask_;
	snapshot_output_mask_ = output_mask_;
	snapshot_surface_clip_horizontal_ = surface_clip_horizontal_;
	snapshot_surface_clip_vertical_ = surface_clip_vertical_;
	snapshot_surface_format_ = surface_format_;
	snapshot_surface_pitch_a_ = surface_pitch_a_;
	snapshot_surface_color_a_offset_ = surface_color_a_offset_;
	snapshot_scissor_horizontal_ = scissor_horizontal_;
	snapshot_scissor_vertical_ = scissor_vertical_;
	snapshot_viewport_horizontal_ = viewport_horizontal_;
	snapshot_viewport_vertical_ = viewport_vertical_;
	snapshot_viewport_offset_ = viewport_offset_;
	snapshot_viewport_scale_ = viewport_scale_;
	snapshot_texture_state_ = pipeline_state_.texture;
	if (!defer_json) build_json();
}

void ShaderCapture::capture_first_vertex_inputs(const AddressContext& context, const VertexDataState& state,
                                               const InterleavedLayout& layout,
                                               std::span<const ResolvedBlock> blocks, u32 first, u32 count,
                                               bool indexed, bool produce_frame, bool defer_json)
{
	if (attempted_first_vertex_inputs_)
	{
		return;
	}
	attempted_first_vertex_inputs_ = true;
	capture_context_ = context;
	first_vertex_input_mask_ = state.input_mask;
	u32 captured_mask = 0;
	for (size_t block_index = 0; block_index < layout.blocks.size(); ++block_index)
	{
		const InterleavedBlock& block = layout.blocks[block_index];
		const auto resolved = std::find_if(blocks.begin(), blocks.end(), [block_index](const ResolvedBlock& item) {
			return item.block_index == static_cast<u32>(block_index);
		});
		for (const InterleavedLocation& location : block.locations)
		{
			if (location.index >= kVertexAttributeCount)
			{
				continue;
			}
			const VertexArrayInput& input = state.arrays[location.index];
			if (!input.format.enabled())
			{
				continue;
			}
			CapturedAttribute captured;
			captured.index = location.index;
			captured_mask |= 1u << location.index;
			captured.stride = block.attribute_stride;
			captured.base_offset = input.base_address() - block.base_offset;
			if (indexed)
			{
				captured.error = "indexed first-draw vertex gathering is not implemented";
			}
			else if (input.format.frequency > 1)
			{
				captured.error = "frequency-divided first-draw vertex gathering is not implemented";
			}
			else if (resolved == blocks.end())
			{
				captured.error = "resolved guest vertex block is unavailable";
			}
			else
			{
				captured.block_ea = resolved->ea;
				const u64 start = static_cast<u64>(resolved->ea) + static_cast<u64>(first) * block.attribute_stride;
				if (start > 0xffffffffull)
				{
					captured.error = "first vertex address overflows guest address space";
				}
				else
				{
					VertexAttribute attribute;
					attribute.index = location.index;
					attribute.type = input.format.type;
					attribute.size = input.format.size;
					attribute.stride = block.attribute_stride;
					attribute.base_offset = captured.base_offset;
					const auto stream = read_vertex_attribute_stream(context, static_cast<u32>(start), count, attribute);
					if (!stream)
					{
						captured.error = "guest vertex bytes could not be fetched or decoded";
					}
					else
					{
						captured.valid = true;
						for (const UnpackedAttribute& value : stream->values)
						{
							captured.values.push_back(value.value);
						}
					}
				}
			}
			first_vertex_inputs_.push_back(std::move(captured));
		}
	}
	for (u32 index = 0; index < kVertexAttributeCount; ++index)
	{
		if ((state.input_mask & (1u << index)) != 0 && (captured_mask & (1u << index)) == 0)
		{
			if (!state.arrays[index].format.enabled())
			{
				if (const auto value = state.register_attributes[index].as_floats())
				{
					CapturedAttribute resolved;
					resolved.index = index;
					resolved.valid = true;
					resolved.values.assign(count, *value);
					first_vertex_inputs_.push_back(std::move(resolved));
					captured_mask |= 1u << index;
					continue;
				}
			}

			CapturedAttribute unresolved;
			unresolved.index = index;
			unresolved.error = state.arrays[index].format.enabled()
				? "guest vertex input was not assigned to a resolved memory block"
				: "vertex attribute register value is not captured by this path";
			first_vertex_inputs_.push_back(std::move(unresolved));
		}
	}
	build_first_cpu_frame(produce_frame);
	if (!defer_json) build_json();
}

void ShaderCapture::try_visible_draw_candidate(const AddressContext& context, const VertexDataState& state,
                                              const InterleavedLayout& layout,
                                              std::span<const ResolvedBlock> blocks, u32 first, u32 count,
                                              PrimitiveType primitive, DrawCommand command, bool indexed)
{
	const u64 draw_index = candidate_draw_index_++;
	if (visible_candidate_frame_.valid || candidate_attempts_ >= 64 || post_capture_shader_mutation_ ||
	    primitive != PrimitiveType::triangles || command != DrawCommand::array || indexed || count != 3)
	{
		return;
	}
	capture_context_ = context;
	++candidate_attempts_;
	const InterleavedBlock* position_block = nullptr;
	const ResolvedBlock* resolved_position_block = nullptr;
	for (size_t b = 0; b < layout.blocks.size(); ++b)
	{
		for (const InterleavedLocation& location : layout.blocks[b].locations)
		{
			if (location.index != 0) continue;
			position_block = &layout.blocks[b];
			const auto found = std::find_if(blocks.begin(), blocks.end(), [b](const ResolvedBlock& item) {
				return item.block_index == static_cast<u32>(b);
			});
			if (found != blocks.end()) resolved_position_block = &*found;
			break;
		}
		if (position_block) break;
	}
	const VertexArrayInput& input = state.arrays[0];
	if (!position_block || !resolved_position_block || !input.format.enabled() || input.format.frequency > 1)
	{
		return;
	}
	const u64 start = static_cast<u64>(resolved_position_block->ea) + static_cast<u64>(first) * position_block->attribute_stride;
	if (start > 0xffffffffull) return;
	VertexAttribute vertex_layout;
	vertex_layout.index = 0;
	vertex_layout.type = input.format.type;
	vertex_layout.size = input.format.size;
	vertex_layout.stride = position_block->attribute_stride;
	vertex_layout.base_offset = input.base_address() - position_block->base_offset;
	const auto stream = read_vertex_attribute_stream(context, static_cast<u32>(start), count, vertex_layout);
	if (!stream) return;

	auto saved_inputs = std::move(first_vertex_inputs_);
	CpuRasterResult saved_frame = std::move(first_cpu_frame_);
	auto saved_positions = std::move(first_cpu_clip_positions_);
	const std::string saved_status = first_cpu_frame_status_;
	const PrimitiveType saved_primitive = first_primitive_;
	const DrawCommand saved_command = first_draw_command_;
	first_vertex_inputs_.clear();
	CapturedAttribute candidate_position;
	candidate_position.index = 0;
	candidate_position.valid = true;
	for (const UnpackedAttribute& value : stream->values) candidate_position.values.push_back(value.value);
	first_vertex_inputs_.push_back(std::move(candidate_position));
	first_primitive_ = PrimitiveType::triangles;
	first_draw_command_ = DrawCommand::array;
	build_first_cpu_frame(false);
	if (first_cpu_frame_.valid && first_cpu_frame_.covered_pixels != 0)
	{
		build_first_cpu_frame(true);
		visible_candidate_frame_ = std::move(first_cpu_frame_);
		visible_candidate_clip_positions_ = std::move(first_cpu_clip_positions_);
		visible_candidate_draw_index_ = draw_index;
		visible_candidate_status_ = "found_with_captured_shader_state";
	}
	first_vertex_inputs_ = std::move(saved_inputs);
	first_cpu_frame_ = std::move(saved_frame);
	first_cpu_clip_positions_ = std::move(saved_positions);
	first_cpu_frame_status_ = saved_status;
	first_primitive_ = saved_primitive;
	first_draw_command_ = saved_command;
}

void ShaderCapture::finish_visible_draw_scan()
{
	if (visible_candidate_frame_.valid)
	{
		visible_candidate_status_ = "found_with_captured_shader_state";
	}
	else if (shader_epoch_budget_exhausted_)
	{
		visible_candidate_status_ = "no_visible_draw_within_shader_epoch_budget";
	}
	else if (post_capture_shader_mutation_)
	{
		visible_candidate_status_ = "stopped_shader_or_target_state_changed";
	}
	else
	{
		visible_candidate_status_ = candidate_attempts_ >= 64
			? "not_found_within_64_candidate_draws" : "not_found_in_available_candidate_draws";
	}
	build_json();
}

void ShaderCapture::adopt_visible_candidate(const ShaderCapture& epoch, u64 draw_index)
{
	if (visible_candidate_frame_.valid && visible_candidate_frame_.covered_pixels != 0)
	{
		return;
	}
	const CpuRasterResult* selected_frame = nullptr;
	const std::vector<std::array<float, 4>>* selected_positions = nullptr;
	if (epoch.has_visible_candidate())
	{
		selected_frame = &epoch.visible_candidate_frame_;
		selected_positions = &epoch.visible_candidate_clip_positions_;
	}
	else if (epoch.first_cpu_frame_.valid && epoch.first_cpu_frame_.covered_pixels != 0)
	{
		selected_frame = &epoch.first_cpu_frame_;
		selected_positions = &epoch.first_cpu_clip_positions_;
	}
	if (!selected_frame)
	{
		return;
	}
	visible_candidate_frame_ = *selected_frame;
	visible_candidate_clip_positions_ = *selected_positions;
	visible_candidate_draw_index_ = draw_index;
	visible_candidate_status_ = "found_with_epoch_shader_snapshot";
	visible_candidate_capture_json_ = epoch.json();
	build_json();
}

void ShaderCapture::set_epoch_scan_summary(u32 epochs, u64 candidates, bool budget_exhausted)
{
	shader_epochs_examined_ = epochs;
	draw_candidates_examined_ = candidates;
	shader_epoch_budget_exhausted_ = budget_exhausted;
	if (!has_visible_candidate())
	{
		visible_candidate_status_ = budget_exhausted
			? "no_visible_draw_within_shader_epoch_budget" : "no_visible_draw_in_scanned_epochs";
	}
	build_json();
}

void ShaderCapture::record_shader_epoch(const ShaderCapture& epoch, u64 draw_index, u32 first, u32 count,
                                        std::span<const ResolvedBlock> blocks)
{
	std::ostringstream summary;
	summary << "{\"draw_index\":" << draw_index
	        << ",\"first\":" << first << ",\"count\":" << count
	        << ",\"primitive\":\"" << primitive_name(epoch.first_primitive_)
	        << "\",\"command\":\"" << draw_command_name(epoch.first_draw_command_)
	        << "\",\"input_mask\":" << epoch.first_vertex_input_mask_
	        << ",\"frame_status\":\"" << epoch.first_cpu_frame_status_ << "\""
	        << ",\"covered_pixels\":" << epoch.first_cpu_frame_.covered_pixels
	        << ",\"blocks\":[";
	for (size_t i = 0; i < blocks.size(); ++i)
	{
		if (i) summary << ',';
		summary << "{\"ea\":\"0x" << std::hex << blocks[i].ea << std::dec
		        << "\",\"size\":" << blocks[i].size << '}';
	}
	summary << "],\"clip_positions\":[";
	for (size_t i = 0; i < epoch.first_cpu_clip_positions_.size(); ++i)
	{
		if (i) summary << ',';
		summary << '[';
		for (size_t component = 0; component < 4; ++component)
		{
			if (component) summary << ',';
			summary << epoch.first_cpu_clip_positions_[i][component];
		}
		summary << ']';
	}
	summary << "]}";
	shader_epoch_summaries_.push_back(summary.str());
}

void ShaderCapture::build_first_cpu_frame(bool produce_pixels)
{
	first_cpu_frame_status_ = "unsupported";
	const bool quad_list = first_primitive_ == PrimitiveType::quads;
	if ((first_primitive_ != PrimitiveType::triangles && !quad_list) ||
	    first_draw_command_ != DrawCommand::array || first_vertex_inputs_.empty() ||
	    !first_vertex_inputs_[0].valid)
	{
		first_cpu_frame_status_ = "unsupported_first_draw_or_position_input";
		return;
	}

	const CapturedAttribute* position = nullptr;
	for (const CapturedAttribute& attribute : first_vertex_inputs_)
	{
		if (attribute.index == 0 && attribute.valid)
		{
			position = &attribute;
			break;
		}
	}
	if (!position || position->values.size() < (quad_list ? 4u : 3u) ||
	    (position->values.size() % (quad_list ? 4u : 3u)) != 0)
	{
		first_cpu_frame_status_ = "unsupported_position_vertex_count";
		return;
	}

	VertexProgramDecodeResult vertex_program = decode_vertex_program(
	    std::span<const u32>(vertex_program_.data(), vertex_program_words_), transform_program_start_);
	if (!vertex_program.valid)
	{
		first_cpu_frame_status_ = "invalid_vertex_program";
		return;
	}
	VertexShaderInputs vertex_inputs;
	for (u32 constant = 0; constant < vertex_inputs.constants.size(); ++constant)
	{
		const u32 word = constant * 4;
		bool valid = true;
		for (u32 component = 0; component < 4; ++component)
		{
			const u32 index = word + component;
			valid &= index < constants_.size() && constants_valid_.test(index);
			if (index < constants_.size())
			{
				vertex_inputs.constants[constant][component] = std::bit_cast<float>(constants_[index]);
			}
		}
		if (valid) vertex_inputs.constants_valid.set(constant);
	}

	auto load_vertex_inputs = [&](u32 vertex_index) {
		vertex_inputs.attributes_valid.reset();
		for (const CapturedAttribute& attribute : first_vertex_inputs_)
		{
			if (!attribute.valid || attribute.values.empty() || attribute.index >= kVertexAttributeCount)
			{
				continue;
			}
			const size_t value_index = std::min<size_t>(vertex_index, attribute.values.size() - 1);
			vertex_inputs.attributes[attribute.index] = attribute.values[value_index];
			vertex_inputs.attributes_valid.set(attribute.index);
		}
	};

	const FragmentProgramDecodeResult fragment_program = decode_fragment_program(
	    std::span<const u8>(fragment_program_.data(), fragment_bytes_), shader_control_);
	if (!fragment_program.valid)
	{
		first_cpu_frame_status_ = "invalid_fragment_program";
		return;
	}

	std::array<UploadedTexture, 16> uploaded_textures{};
	std::array<bool, 16> uploaded_texture_valid{};
	std::array<FragmentTextureBinding, 16> texture_bindings{};
	if (fragment_program.uses_texture)
	{
		for (const FragmentInstructionIr& instruction : fragment_program.instructions)
		{
			if (instruction.opcode != 0x17) continue;
			const u32 unit = instruction.texture_unit;
			if (unit >= texture_bindings.size() || uploaded_texture_valid[unit]) continue;
			const auto descriptor = decode_texture_descriptor(snapshot_texture_state_.units[unit]);
			if (!descriptor)
			{
				first_cpu_frame_status_ = "texture_descriptor_unavailable";
				return;
			}
			TextureUploadResult upload = upload_texture(*descriptor, capture_context_);
			if (!upload.valid)
			{
				first_cpu_frame_status_ = "texture_upload_failed: " + upload.error;
				return;
			}
			uploaded_textures[unit] = std::move(upload.texture);
			uploaded_texture_valid[unit] = true;
			texture_bindings[unit].texture = &uploaded_textures[unit];
			texture_bindings[unit].sampler = decode_texture_sampler(snapshot_texture_state_.units[unit]);
		}
	}

	const u32 width = pipeline_state_.surface.clip_horizontal_seen
		? pipeline_state_.surface.clip_width() : surface_clip_horizontal_ >> 16;
	const u32 height = pipeline_state_.surface.clip_vertical_seen
		? pipeline_state_.surface.clip_height() : surface_clip_vertical_ >> 16;
	CpuRasterConfig config;
	config.width = width;
	config.height = height;
	config.produce_pixels = produce_pixels;
	config.clear_color_buffer = false;
	if (pipeline_state_.viewport.xy_transform_seen())
	{
		CpuViewportTransform viewport;
		viewport.offset = pipeline_state_.viewport.offset;
		viewport.scale = pipeline_state_.viewport.scale;
		if (!pipeline_state_.viewport.z_transform_seen())
		{
			viewport.offset[2] = 0.f;
			viewport.scale[2] = 1.f;
		}
		config.viewport = viewport;
	}
	if (pipeline_state_.scissor.seen() && pipeline_state_.scissor.width != 0 &&
	    pipeline_state_.scissor.height != 0)
	{
		config.scissor = CpuScissorRect{pipeline_state_.scissor.origin_x, pipeline_state_.scissor.origin_y,
		                               pipeline_state_.scissor.width, pipeline_state_.scissor.height};
	}
	if (pipeline_state_.clear.color_seen)
	{
		config.clear_rgba = pipeline_state_.clear.color;
	}
	if (pipeline_state_.clear.surface_seen)
	{
		config.clear_color_buffer = pipeline_state_.clear.clear_color();
		config.clear_color_mask = {
		    (pipeline_state_.clear.surface_raw & 0x10u) != 0,
		    (pipeline_state_.clear.surface_raw & 0x20u) != 0,
		    (pipeline_state_.clear.surface_raw & 0x40u) != 0,
		    (pipeline_state_.clear.surface_raw & 0x80u) != 0,
		};
	}
	config.depth.test_enabled = pipeline_state_.depth.test_enabled;
	config.depth.write_enabled = pipeline_state_.depth.write_enabled;
	config.depth.function = pipeline_state_.depth.function;
	config.depth.bounds_test_enabled = pipeline_state_.depth.bounds_test_enabled;
	config.depth.bounds_min = pipeline_state_.depth.bounds_min;
	config.depth.bounds_max = pipeline_state_.depth.bounds_max;
	config.stencil.enabled = pipeline_state_.stencil.test_enabled;
	config.stencil.read_mask = pipeline_state_.stencil.front.function_mask;
	config.stencil.write_mask = pipeline_state_.stencil.mask;
	config.stencil.reference = pipeline_state_.stencil.front.reference;
	config.stencil.front.function = pipeline_state_.stencil.front.function;
	config.stencil.front.fail = pipeline_state_.stencil.front.fail;
	config.stencil.front.zfail = pipeline_state_.stencil.front.zfail;
	config.stencil.front.zpass = pipeline_state_.stencil.front.zpass;
	config.stencil.back.function = pipeline_state_.stencil.back.function;
	config.stencil.back.fail = pipeline_state_.stencil.back.fail;
	config.stencil.back.zfail = pipeline_state_.stencil.back.zfail;
	config.stencil.back.zpass = pipeline_state_.stencil.back.zpass;
	config.stencil.two_sided = pipeline_state_.stencil.two_sided;
	config.blend.enabled = pipeline_state_.blend.enabled;
	config.blend.source_rgb = pipeline_state_.blend.source_rgb;
	config.blend.source_alpha = pipeline_state_.blend.source_alpha;
	config.blend.destination_rgb = pipeline_state_.blend.destination_rgb;
	config.blend.destination_alpha = pipeline_state_.blend.destination_alpha;
	config.blend.equation_rgb = pipeline_state_.blend.equation_rgb;
	config.blend.equation_alpha = pipeline_state_.blend.equation_alpha;
	config.blend.constant = pipeline_state_.blend.color;
	config.blend.write_mask = pipeline_state_.blend.color_write_mask;
	config.clear_depth_buffer = pipeline_state_.clear.clear_depth();
	config.clear_stencil_buffer = pipeline_state_.clear.clear_stencil();
	config.clear_stencil = pipeline_state_.clear.stencil;
	if (pipeline_state_.clear.zstencil_seen)
	{
		config.clear_depth = pipeline_state_.surface.depth_format == SurfaceDepthFormat::z24s8
			? static_cast<float>(pipeline_state_.clear.z24) / 16777215.f
			: static_cast<float>(pipeline_state_.clear.z16) / 65535.f;
	}
	if (pipeline_state_.clear.rect_seen())
	{
		config.clear_rect = CpuScissorRect{pipeline_state_.clear.rect_x(), pipeline_state_.clear.rect_y(),
		                                   pipeline_state_.clear.rect_width(),
		                                   pipeline_state_.clear.rect_height()};
	}
	std::vector<CpuRasterVertex> vertices;
	vertices.reserve(position->values.size());
	first_cpu_clip_positions_.clear();
	for (size_t i = 0; i < position->values.size(); ++i)
	{
		load_vertex_inputs(static_cast<u32>(i));
		const VertexShaderResult per_vertex = execute_vertex_program(vertex_program, vertex_inputs);
		if (!per_vertex.valid || !per_vertex.outputs_written.test(0))
		{
			first_cpu_frame_status_ = per_vertex.errors.empty()
				? "vertex_execution_failed"
				: "vertex_execution_failed: " + per_vertex.errors.front();
			return;
		}

		FragmentShaderInputs fragment_inputs;
		fragment_inputs.textures = texture_bindings;
		CpuFragmentAttributes fragment_attributes;
		for (u32 attribute = 0; attribute < fragment_inputs.attributes.size(); ++attribute)
		{
			const u32 source_register = fragment_attribute_vertex_register(attribute);
			if (source_register >= per_vertex.outputs.size() || !per_vertex.outputs_written.test(source_register))
			{
				continue;
			}
			ShaderVec4 value = per_vertex.outputs[source_register];
			if (attribute == 3)
			{
				value = {value[0], value[0], value[0], value[0]};
			}
			fragment_inputs.attributes[attribute] = value;
			fragment_inputs.attributes_valid.set(attribute);
			fragment_attributes.values[attribute] = value;
			fragment_attributes.valid.set(attribute);
		}
		const FragmentShaderResult fragment_result = execute_fragment_program(fragment_program, fragment_inputs);
		if (!fragment_result.valid || !fragment_result.color_valid)
		{
			first_cpu_frame_status_ = fragment_result.errors.empty()
				? "fragment_execution_failed"
				: "fragment_execution_failed: " + fragment_result.errors.front();
			return;
		}

		first_cpu_clip_positions_.push_back(per_vertex.outputs[0]);
		vertices.push_back({per_vertex.outputs[0], fragment_result.color, fragment_attributes});
	}
	config.fragment_shader = [&fragment_program, &texture_bindings](const CpuFragmentAttributes& attributes,
	                                                               u32 /*x*/, u32 /*y*/) {
		FragmentShaderInputs inputs;
		inputs.textures = texture_bindings;
		inputs.attributes = attributes.values;
		inputs.attributes_valid = attributes.valid;
		const FragmentShaderResult result = execute_fragment_program(fragment_program, inputs);
		return result.valid && result.color_valid ? result.color : ShaderVec4{};
	};
	first_cpu_frame_ = quad_list ? rasterize_quad_list(vertices, config)
	                             : rasterize_triangle_list(vertices, config);
	first_cpu_frame_status_ = !first_cpu_frame_.valid ? "rasterization_failed"
		: first_cpu_frame_.covered_pixels == 0 ? "cpu_reference_frame_no_coverage"
		: "cpu_reference_frame";
}

std::string ShaderCapture::first_cpu_frame_ppm() const
{
	const CpuRasterResult& frame = visible_candidate_frame_.valid ? visible_candidate_frame_ : first_cpu_frame_;
	if (!frame.valid)
	{
		return {};
	}
	std::string ppm = "P6\n" + std::to_string(frame.width) + " " +
	                  std::to_string(frame.height) + "\n255\n";
	ppm.reserve(ppm.size() + static_cast<size_t>(frame.width) * frame.height * 3);
	for (size_t i = 0; i + 3 < frame.rgba8.size(); i += 4)
	{
		ppm.push_back(static_cast<char>(frame.rgba8[i + 0]));
		ppm.push_back(static_cast<char>(frame.rgba8[i + 1]));
		ppm.push_back(static_cast<char>(frame.rgba8[i + 2]));
	}
	return ppm;
}

void ShaderCapture::build_json()
{
	bool vp_contiguous = vertex_program_words_ >= 4 && (vertex_program_words_ % 4) == 0;
	for (u32 i = 0; vp_contiguous && i < vertex_program_words_; ++i)
	{
		vp_contiguous = vertex_program_valid_.test(i);
	}
	const bool complete = saw_transform_start_ && transform_program_start_ < vertex_program_words_ / 4 &&
	                      vp_contiguous && saw_fragment_program_ && saw_shader_control_ && fragment_complete_ &&
	                      saw_input_mask_ && saw_output_mask_ && !malformed_;
	const VertexProgramDecodeResult decoded = decode_vertex_program(
	    std::span<const u32>(vertex_program_.data(), vertex_program_words_), transform_program_start_);
	const FragmentProgramDecodeResult fragment_decoded = decode_fragment_program(
	    std::span<const u8>(fragment_program_.data(), fragment_bytes_), shader_control_);
	std::array<bool, 468> referenced_constants{};
	for (const VertexInstructionIr& instruction : decoded.instructions)
	{
		for (const VertexSource& source : instruction.sources)
		{
			if (source.type == VertexRegisterType::constant && source.index < referenced_constants.size())
			{
				referenced_constants[source.index] = true;
			}
		}
	}
	std::ostringstream out;
	out << "{\"schema\":1,\"first_draw\":true"
	    << ",\"status\":\"" << (malformed_ ? "malformed" : complete ? "complete" : "incomplete") << "\""
	    << ",\"complete\":" << (complete ? "true" : "false")
	    << ",\"malformed\":" << (malformed_ ? "true" : "false")
	    << ",\"transform_start_seen\":" << (saw_transform_start_ ? "true" : "false")
	    << ",\"fragment_address_seen\":" << (saw_fragment_program_ ? "true" : "false")
	    << ",\"shader_control_seen\":" << (saw_shader_control_ ? "true" : "false")
	    << ",\"input_mask_seen\":" << (saw_input_mask_ ? "true" : "false")
	    << ",\"output_mask_seen\":" << (saw_output_mask_ ? "true" : "false")
	    << ",\"first_draw_state\":";
	if (!saw_first_draw_)
	{
		out << "null";
	}
	else
	{
		out << "{\"primitive\":\"" << primitive_name(first_primitive_)
		    << "\",\"primitive_value\":" << static_cast<u32>(first_primitive_)
		    << ",\"command\":\"" << draw_command_name(first_draw_command_)
		    << "\",\"range_count\":" << first_draw_range_count_
		    << ",\"vertex_count\":" << first_draw_vertex_count_ << '}';
	}
	out << ",\"first_vertex_inputs\":{";
	if (!attempted_first_vertex_inputs_)
	{
		out << "\"status\":\"not_captured\",\"attributes\":[]}";
	}
	else
	{
		const bool all_valid = std::all_of(first_vertex_inputs_.begin(), first_vertex_inputs_.end(),
		                                  [](const CapturedAttribute& attribute) { return attribute.valid; });
		out << "\"status\":\"" << (all_valid ? "complete" : "partial")
		    << "\",\"input_mask\":" << first_vertex_input_mask_ << ",\"attributes\":[";
		for (size_t i = 0; i < first_vertex_inputs_.size(); ++i)
		{
			if (i) out << ',';
			const CapturedAttribute& attribute = first_vertex_inputs_[i];
			out << "{\"index\":" << attribute.index << ",\"valid\":"
			    << (attribute.valid ? "true" : "false") << ",\"block_ea\":\"0x"
			    << std::hex << attribute.block_ea << std::dec << "\",\"stride\":"
			    << attribute.stride << ",\"base_offset\":" << attribute.base_offset;
			if (!attribute.valid)
			{
				out << ",\"error\":\"" << attribute.error << "\"";
			}
			out << ",\"values\":[";
			for (size_t v = 0; v < attribute.values.size(); ++v)
			{
				if (v) out << ',';
				out << '[';
				for (size_t c = 0; c < 4; ++c)
				{
					if (c) out << ',';
					out << attribute.values[v][c];
				}
				out << ']';
			}
			out << "]}";
		}
		out << "]}";
	}
	out << ",\"cpu_frame\":{\"status\":\"" << first_cpu_frame_status_ << "\"";
	if (first_cpu_frame_.valid)
	{
		out << ",\"width\":" << first_cpu_frame_.width << ",\"height\":" << first_cpu_frame_.height
		    << ",\"covered_pixels\":" << first_cpu_frame_.covered_pixels
		    << ",\"input_triangles\":" << first_cpu_frame_.input_triangles
		    << ",\"clipped_triangles\":" << first_cpu_frame_.clipped_triangles
		    << ",\"discarded_triangles\":" << first_cpu_frame_.discarded_triangles;
	}
	out << ",\"clip_positions\":[";
	for (size_t i = 0; i < first_cpu_clip_positions_.size(); ++i)
	{
		if (i) out << ',';
		out << '[';
		for (size_t c = 0; c < 4; ++c)
		{
			if (c) out << ',';
			out << first_cpu_clip_positions_[i][c];
		}
		out << ']';
	}
	out << ']';
	out << "}";
	out << ",\"visible_candidate\":{\"status\":\"" << visible_candidate_status_
	    << "\",\"draw_index\":" << visible_candidate_draw_index_
	    << ",\"candidate_draws_examined\":" << draw_candidates_examined_
	    << ",\"shader_epochs_examined\":" << shader_epochs_examined_
	    << ",\"epoch_budget_exhausted\":" << (shader_epoch_budget_exhausted_ ? "true" : "false")
	    << ",\"first_state_change_method\":\"0x" << std::hex << post_capture_mutation_method_
	    << "\",\"first_state_change_packet_method\":\"0x" << post_capture_mutation_packet_method_
	    << std::dec << "\"";
	if (visible_candidate_frame_.valid)
	{
		out << ",\"covered_pixels\":" << visible_candidate_frame_.covered_pixels
		    << ",\"width\":" << visible_candidate_frame_.width
		    << ",\"height\":" << visible_candidate_frame_.height
		    << ",\"clip_positions\":[";
		for (size_t i = 0; i < visible_candidate_clip_positions_.size(); ++i)
		{
			if (i) out << ',';
			out << '[';
			for (size_t c = 0; c < 4; ++c)
			{
				if (c) out << ',';
				out << visible_candidate_clip_positions_[i][c];
			}
			out << ']';
		}
		out << ']';
	}
	if (!visible_candidate_capture_json_.empty())
	{
		out << ",\"shader_snapshot\":" << visible_candidate_capture_json_;
	}
	out << '}';
	out << ",\"shader_epochs\":[";
	for (size_t i = 0; i < shader_epoch_summaries_.size(); ++i)
	{
		if (i) out << ',';
		out << shader_epoch_summaries_[i];
	}
	out << ']';
	out << ",\"surface_state\":{\"clip_horizontal_seen\":" << (saw_surface_clip_horizontal_ ? "true" : "false")
	    << ",\"clip_horizontal\":\"0x" << std::hex << surface_clip_horizontal_ << "\""
	    << ",\"clip_vertical_seen\":" << (saw_surface_clip_vertical_ ? "true" : "false")
	    << ",\"clip_vertical\":\"0x" << surface_clip_vertical_ << "\""
	    << ",\"format_seen\":" << (saw_surface_format_ ? "true" : "false")
	    << ",\"format\":\"0x" << surface_format_ << "\",\"color_format\":" << std::dec << (surface_format_ & 0x1fu)
	    << ",\"color_format_name\":\"" << surface_color_format_name(surface_format_ & 0x1fu) << "\""
	    << ",\"clip_x\":" << (surface_clip_horizontal_ & 0xffffu)
	    << ",\"clip_width\":" << (surface_clip_horizontal_ >> 16)
	    << ",\"clip_y\":" << (surface_clip_vertical_ & 0xffffu)
	    << ",\"clip_height\":" << (surface_clip_vertical_ >> 16)
	    << ",\"pitch_a_seen\":" << (saw_surface_pitch_a_ ? "true" : "false")
	    << ",\"pitch_a\":" << surface_pitch_a_
	    << ",\"color_a_offset_seen\":" << (saw_surface_color_a_offset_ ? "true" : "false")
	    << ",\"color_a_offset\":\"0x" << std::hex << surface_color_a_offset_ << "\""
	    << ",\"scissor_horizontal_seen\":" << (saw_scissor_horizontal_ ? "true" : "false")
	    << ",\"scissor_horizontal\":\"0x" << scissor_horizontal_ << "\""
	    << ",\"scissor_vertical_seen\":" << (saw_scissor_vertical_ ? "true" : "false")
	    << ",\"scissor_vertical\":\"0x" << scissor_vertical_ << "\""
	    << ",\"viewport_horizontal_seen\":" << (saw_viewport_horizontal_ ? "true" : "false")
	    << ",\"viewport_horizontal\":\"0x" << viewport_horizontal_ << "\""
	    << ",\"viewport_vertical_seen\":" << (saw_viewport_vertical_ ? "true" : "false")
	    << ",\"viewport_vertical\":\"0x" << viewport_vertical_ << "\",\"viewport_offset_bits\":[";
	for (u32 i = 0; i < viewport_offset_.size(); ++i)
	{
		if (i) out << ',';
		out << "{\"seen\":" << (saw_viewport_offset_[i] ? "true" : "false")
		    << ",\"bits\":\"0x" << std::hex << viewport_offset_[i] << "\"}";
	}
	out << "],\"viewport_scale_bits\":[";
	for (u32 i = 0; i < viewport_scale_.size(); ++i)
	{
		if (i) out << ',';
		out << "{\"seen\":" << (saw_viewport_scale_[i] ? "true" : "false")
		    << ",\"bits\":\"0x" << std::hex << viewport_scale_[i] << "\"}";
	}
	out << "],\"viewport_offset\":[";
	for (u32 i = 0; i < viewport_offset_.size(); ++i)
	{
		if (i) out << ',';
		if (saw_viewport_offset_[i]) out << std::bit_cast<float>(viewport_offset_[i]);
		else out << "null";
	}
	out << "],\"viewport_scale\":[";
	for (u32 i = 0; i < viewport_scale_.size(); ++i)
	{
		if (i) out << ',';
		if (saw_viewport_scale_[i]) out << std::bit_cast<float>(viewport_scale_[i]);
		else out << "null";
	}
	out << "]}";
	out << ",\"render_state\":{\"blend_enabled_seen\":"
	    << (pipeline_state_.blend.enable_seen ? "true" : "false")
	    << ",\"blend_enabled\":" << (pipeline_state_.blend.enabled ? "true" : "false")
	    << ",\"blend_source_rgb\":" << static_cast<int>(pipeline_state_.blend.source_rgb)
	    << ",\"blend_destination_rgb\":" << static_cast<int>(pipeline_state_.blend.destination_rgb)
	    << ",\"blend_source_alpha\":" << static_cast<int>(pipeline_state_.blend.source_alpha)
	    << ",\"blend_destination_alpha\":" << static_cast<int>(pipeline_state_.blend.destination_alpha)
	    << ",\"blend_equation_rgb\":" << static_cast<int>(pipeline_state_.blend.equation_rgb)
	    << ",\"blend_equation_alpha\":" << static_cast<int>(pipeline_state_.blend.equation_alpha)
	    << ",\"blend_color_write_mask\":[";
	for (u32 i = 0; i < pipeline_state_.blend.color_write_mask.size(); ++i)
	{
		if (i) out << ',';
		out << (pipeline_state_.blend.color_write_mask[i] ? "true" : "false");
	}
	out << "],\"depth_test_enabled_seen\":" << (pipeline_state_.depth.test_enabled_seen ? "true" : "false")
	    << ",\"depth_test_enabled\":" << (pipeline_state_.depth.test_enabled ? "true" : "false")
	    << ",\"depth_write_enabled\":" << (pipeline_state_.depth.write_enabled ? "true" : "false")
	    << '}';
	out << ",\"texture_state\":{\"units\":[";
	bool first_texture_unit = true;
	for (u32 i = 0; i < snapshot_texture_state_.units.size(); ++i)
	{
		const TextureUnitState& tex = snapshot_texture_state_.units[i];
		if (!tex.seen())
		{
			continue;
		}
		if (!first_texture_unit) out << ',';
		first_texture_unit = false;
		out << "{\"index\":" << i
		    << ",\"offset_seen\":" << (tex.offset_seen ? "true" : "false")
		    << ",\"offset\":\"0x" << std::hex << tex.offset << "\""
		    << ",\"format_seen\":" << (tex.format_seen ? "true" : "false")
		    << ",\"format\":\"0x" << std::hex << tex.format << "\""
		    << ",\"format_code\":" << std::dec << tex.format_code()
		    << ",\"format_base_code\":" << tex.format_base_code()
		    << ",\"format_name\":\"" << texture_format_name(tex.format_code()) << "\""
		    << ",\"linear\":" << (tex.linear() ? "true" : "false")
		    << ",\"unnormalized\":" << (tex.unnormalized() ? "true" : "false")
		    << ",\"swizzled\":" << (tex.swizzled() ? "true" : "false")
		    << ",\"location_code\":" << tex.location_code()
		    << ",\"location_name\":\"" << texture_location_name(tex.location_code()) << "\""
		    << ",\"cubemap\":" << (tex.cubemap() ? "true" : "false")
		    << ",\"dimension\":" << tex.dimension_code()
		    << ",\"dimension_name\":\"" << texture_dimension_name(tex.dimension_code()) << "\""
		    << ",\"mipmap\":" << tex.mipmap()
		    << ",\"width\":" << tex.width() << ",\"height\":" << tex.height()
		    << ",\"pitch\":" << tex.pitch() << ",\"depth\":" << tex.depth()
		    << ",\"address_seen\":" << (tex.address_seen ? "true" : "false")
		    << ",\"address\":\"0x" << std::hex << tex.address << "\""
		    << ",\"control0_seen\":" << (tex.control0_seen ? "true" : "false")
		    << ",\"control0\":\"0x" << std::hex << tex.control0 << "\""
		    << ",\"enabled\":" << (tex.enabled() ? "true" : "false")
		    << ",\"filter_seen\":" << (tex.filter_seen ? "true" : "false")
		    << ",\"filter\":\"0x" << std::hex << tex.filter << "\""
		    << ",\"image_rect_seen\":" << (tex.image_rect_seen ? "true" : "false")
		    << ",\"image_rect\":\"0x" << std::hex << tex.image_rect << "\""
		    << ",\"border_color_seen\":" << (tex.border_color_seen ? "true" : "false")
		    << ",\"border_color\":\"0x" << std::hex << tex.border_color << "\""
		    << ",\"control1_seen\":" << (tex.control1_seen ? "true" : "false")
		    << ",\"control1\":\"0x" << std::hex << tex.control1 << "\""
		    << ",\"control3_seen\":" << (tex.control3_seen ? "true" : "false")
		    << ",\"control3\":\"0x" << std::hex << tex.control3 << "\"}";
	}
	out << "]}";
	out << std::dec
	    << ",\"transform_program_start\":" << transform_program_start_
	    << ",\"transform_program_words\":" << vertex_program_words_
	    << ",\"fragment_address\":\"0x" << std::hex << (fragment_program_value_ & ~3u) << "\""
	    << ",\"fragment_location_code\":" << std::dec << (fragment_program_value_ & 3u)
	    << ",\"fragment_bytes\":" << fragment_bytes_
	    << ",\"fragment_complete\":" << (fragment_complete_ ? "true" : "false")
	    << ",\"shader_control\":\"0x" << std::hex << shader_control_ << "\""
	    << ",\"transform_constant_load_seen\":" << (saw_constant_load_ ? "true" : "false")
	    << ",\"transform_constant_load\":" << std::dec << transform_constant_load_
	    << ",\"transform_constant_load_writes\":" << constant_load_writes_
	    << ",\"transform_constant_method_writes\":" << constant_method_writes_
	    << ",\"constant_words\":" << constants_valid_.count()
	    << ",\"input_mask\":\"0x" << std::hex << input_mask_ << "\""
	    << ",\"output_mask\":\"0x" << output_mask_ << "\",\"constants\":[";
	bool first = true;
	for (u32 i = 0; i < kTransformConstantWords; ++i)
	{
		if (!constants_valid_.test(i)) continue;
		if (!first) out << ',';
		first = false;
		out << "[" << std::dec << i << ",\"0x" << std::hex << constants_[i] << "\"]";
	}
	out << "],\"transform_constant_load_values\":[";
	out << std::dec;
	for (u32 i = 0; i < constant_load_values_count_; ++i)
	{
		if (i) out << ',';
		out << constant_load_values_[i];
	}
	out << "],\"input_mask_attributes\":[";
	first = true;
	for (u32 i = 0; i < 16; ++i)
	{
		if ((input_mask_ & (1u << i)) == 0) continue;
		if (!first) out << ',';
		first = false;
		out << '\"' << input_attribute_name(i) << '\"';
	}
	out << "],\"output_mask_attributes\":[";
	first = true;
	for (u32 i = 0; i < 22; ++i)
	{
		if ((output_mask_ & (1u << i)) == 0) continue;
		if (!first) out << ',';
		first = false;
		out << '\"' << output_attribute_name(i) << '\"';
	}
	out << "],\"shader_interface\":{\"vertex_inputs\":[";
	first = true;
	for (u32 i = 0; i < 16; ++i)
	{
		if ((input_mask_ & (1u << i)) == 0) continue;
		if (!first) out << ',';
		first = false;
		out << '\"' << input_attribute_name(i) << '\"';
	}
	out << "],\"vertex_outputs\":[";
	first = true;
	for (u32 i = 0; i < 22; ++i)
	{
		if ((output_mask_ & (1u << i)) == 0) continue;
		if (!first) out << ',';
		first = false;
		out << '\"' << output_attribute_name(i) << '\"';
	}
	out << "],\"fragment_inputs\":[";
	first = true;
	std::array<bool, 15> fragment_input_mask{};
	for (const FragmentInstructionIr& instruction : fragment_decoded.instructions)
	{
		for (const FragmentSource& source : instruction.sources)
		{
			if (source.type == FragmentRegisterType::input && source.index < fragment_input_mask.size())
			{
				fragment_input_mask[source.index] = true;
			}
		}
	}
	for (u32 i = 0; i < fragment_input_mask.size(); ++i)
	{
		if (!fragment_input_mask[i]) continue;
		if (!first) out << ',';
		first = false;
		static constexpr const char* fragment_names[] = {
			"WPOS", "COL0", "COL1", "FOGC", "TEX0", "TEX1", "TEX2", "TEX3",
			"TEX4", "TEX5", "TEX6", "TEX7", "TEX8", "TEX9", "SSA",
		};
		out << '\"' << fragment_names[i] << '\"';
	}
	out << "]},\"transform_constant_analysis\":{\"status\":\"" << std::dec;
	const bool has_references = std::any_of(referenced_constants.begin(), referenced_constants.end(), [](bool v) { return v; });
	const bool has_method_writes = constant_method_writes_ != 0;
	bool all_referenced_uploaded = has_references;
	for (u32 id = 0; id < referenced_constants.size(); ++id)
	{
		if (!referenced_constants[id]) continue;
		for (u32 component = 0; component < 4; ++component)
		{
			all_referenced_uploaded &= constants_valid_.test(id * 4 + component);
		}
	}
	out << (!has_references ? "vertex_program_has_no_constant_references" :
	        !has_method_writes ? "no_transform_constant_methods_observed" :
	        all_referenced_uploaded ? "all_referenced_constant_components_observed" : "referenced_components_missing_or_partial")
	    << "\",\"referenced_ids\":[";
	first = true;
	for (u32 id = 0; id < referenced_constants.size(); ++id)
	{
		if (!referenced_constants[id]) continue;
		if (!first) out << ',';
		first = false;
		out << id;
	}
	out << "],\"unwritten_referenced_ids\":[";
	first = true;
	for (u32 id = 0; id < referenced_constants.size(); ++id)
	{
		if (!referenced_constants[id]) continue;
		bool any = false;
		for (u32 component = 0; component < 4; ++component) any |= constants_valid_.test(id * 4 + component);
		if (any) continue;
		if (!first) out << ',';
		first = false;
		out << id;
	}
	out << "],\"partial_referenced_ids\":[";
	first = true;
	for (u32 id = 0; id < referenced_constants.size(); ++id)
	{
		if (!referenced_constants[id]) continue;
		u32 count = 0;
		for (u32 component = 0; component < 4; ++component) count += constants_valid_.test(id * 4 + component) ? 1u : 0u;
		if (count == 0 || count == 4) continue;
		if (!first) out << ',';
		first = false;
		out << id;
	}
	out << "]},\"vertex_program\":[";
	first = true;
	for (u32 i = 0; i < vertex_program_words_; ++i)
	{
		if (!vertex_program_valid_.test(i)) continue;
		if (!first) out << ',';
		first = false;
		out << "[" << std::dec << i << ",\"0x" << std::hex << vertex_program_[i] << "\"]";
	}
	out << "],\"fragment_program_hex\":\"";
	for (u32 i = 0; i < fragment_bytes_; ++i)
	{
		constexpr char digits[] = "0123456789abcdef";
		out << digits[fragment_program_[i] >> 4] << digits[fragment_program_[i] & 15];
	}
	out << "\",\"vertex_program_ir\":" << vertex_program_ir_json(decoded)
	    << ",\"fragment_program_ir\":" << fragment_program_ir_json(fragment_decoded)
	    << ",\"references\":{"
	    << "\"method_offsets_bytes\":{\"SET_SHADER_PROGRAM\":\"0x08e4\",\"SET_SHADER_CONTROL\":\"0x1d60\",\"SET_TRANSFORM_PROGRAM\":\"0x0b80\",\"SET_TRANSFORM_PROGRAM_LOAD\":\"0x1e9c\",\"SET_TRANSFORM_PROGRAM_START\":\"0x1ea0\",\"SET_TRANSFORM_CONSTANT_LOAD\":\"0x1efc\",\"SET_TRANSFORM_CONSTANT\":\"0x1f00\",\"SET_VERTEX_ATTRIB_INPUT_MASK\":\"0x1ff0\",\"SET_VERTEX_ATTRIB_OUTPUT_MASK\":\"0x1ff4\",\"SET_SURFACE_CLIP_HORIZONTAL\":\"0x0200\",\"SET_SURFACE_CLIP_VERTICAL\":\"0x0204\",\"SET_SURFACE_FORMAT\":\"0x0208\",\"SET_SURFACE_PITCH_A\":\"0x020c\",\"SET_SURFACE_COLOR_AOFFSET\":\"0x0210\",\"SET_SCISSOR_HORIZONTAL\":\"0x08c0\",\"SET_SCISSOR_VERTICAL\":\"0x08c4\",\"SET_VIEWPORT_HORIZONTAL\":\"0x0a00\",\"SET_VIEWPORT_VERTICAL\":\"0x0a04\",\"SET_VIEWPORT_OFFSET\":\"0x0a20\",\"SET_VIEWPORT_SCALE\":\"0x0a30\"},"
	    << "\"rpcs3_registers\":\"rpcs3/rpcs3/Emu/RSX/gcm_enums.h\","
	    << "\"rpcs3_upload_handler\":\"rpcs3/rpcs3/Emu/RSX/NV47/HW/nv4097.cpp\","
	    << "\"rpcs3_vertex_layout\":\"rpcs3/rpcs3/Emu/RSX/Program/RSXVertexProgram.h\","
	    << "\"rpcs3_vertex_decompiler\":\"rpcs3/rpcs3/Emu/RSX/Program/VertexProgramDecompiler.cpp\","
	    << "\"rpcs3_input_attributes\":\"rpcs3/rpcs3/Emu/RSX/Program/VertexProgramDecompiler.cpp:GetSRC\","
	    << "\"rpcs3_output_attributes\":\"rpcs3/rpcs3/Emu/RSX/rsx_decode.h:SET_VERTEX_ATTRIB_OUTPUT_MASK\","
	    << "\"rpcs3_fragment_layout\":\"rpcs3/rpcs3/Emu/RSX/Program/RSXFragmentProgram.h\","
	    << "\"rpcs3_fragment_opcodes\":\"rpcs3/rpcs3/Emu/RSX/Program/Assembler/FPOpcodes.h\","
	    << "\"rpcs3_fragment_decompiler\":\"rpcs3/rpcs3/Emu/RSX/Program/FragmentProgramDecompiler.cpp\","
	    << "\"rpcs3_shader_control_decoder\":\"rpcs3/rpcs3/Emu/RSX/rsx_decode.h:NV4097_SET_SHADER_CONTROL\","
	    << "\"rpcs3_fragment_output_mapping\":\"rpcs3/rpcs3/Emu/RSX/Program/FragmentProgramDecompiler.cpp:get_fragment_program_output_set\","
	    << "\"rpcs3_fragment_length\":\"rpcs3/rpcs3/Emu/RSX/Program/ProgramStateCache.cpp:get_fragment_program_ucode_size\","
	    << "\"rpcs3_surface_format\":\"rpcs3/rpcs3/Emu/RSX/gcm_enums.h:surface_color_format\","
	    << "\"rpcs3_surface_clip\":\"rpcs3/rpcs3/Emu/RSX/rsx_decode.h:SET_SURFACE_CLIP_HORIZONTAL/SET_SURFACE_CLIP_VERTICAL\","
	    << "\"rpcs3_viewport_registers\":\"rpcs3/rpcs3/Emu/RSX/gcm_enums.h:SET_VIEWPORT_HORIZONTAL/SET_VIEWPORT_VERTICAL/SET_VIEWPORT_SCALE/SET_VIEWPORT_OFFSET\","
	    << "\"rpcs3_viewport_transform\":\"rpcs3/rpcs3/Emu/RSX/GL/GLVertexProgram.cpp:scale_offset_mat\"}"
	    << ",\"notes\":{\"uploaded_words\":\"guest big-endian FIFO words; RPCS3 transform uploads use copy_data_swap_u32\",\"vertex_data_registers\":\"SET_VERTEX_DATA* values are stored in big-endian element order by the nv4097 set_vertex_data_impl rule and decoded back to shader floats\",\"constant_word_index\":\"vector register id * 4 + component; SET_TRANSFORM_CONSTANT_LOAD supplies the base vector register id\",\"raster_target\":\"sample surface state is captured; CPU output is logical RGBA8 reference pixels and is not packed guest surface memory\",\"fragment_bytes\":\"raw guest memory bytes; bounded scan for END bit in instruction word 0\",\"fragment_temp50\":\"not used; the fragment MOV reads COL0 supplied by vertex output 1\",\"cpu_frame_policy\":\"execute the captured vertex program with memory and SET_VERTEX_DATA* register attributes; map written vertex outputs to same-index fragment inputs; execute the fragment program per vertex; rasterize the first triangle with the CPU reference rasterizer\",\"shader_execution\":\"bounded captured subset only\"}"
	    << "}";
	json_ = out.str();
}

} // namespace cellforge::rsx
