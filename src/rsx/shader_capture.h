#pragma once

#include "fifo.h"
#include "draw_call.h"
#include "rsx_address.h"
#include "vertex_data_state.h"
#include "vertex_stream.h"
#include "cpu_rasterizer.h"
#include "render_state.h"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <string>
#include <span>

namespace cellforge::rsx {

// Fixed-size snapshot of the shader-related RSX state at the first draw.
// Buffers are deliberately capped to the sizes used by RPCS3's RSX registers.
class ShaderCapture
{
public:
	static constexpr u32 kVertexProgramWords = 544u * 4u;
	static constexpr u32 kTransformConstantWords = 468u * 4u;
	static constexpr u32 kMaxFragmentBytes = 16u * 1024u;

	void observe(const RegisterPair& pair);
	static bool tracks_pair(const RegisterPair& pair);
	void reset_draw_snapshot();
	void capture_first_draw(const AddressContext& context, const DrawCall* first_draw = nullptr,
	                        bool defer_json = false);
	void capture_first_vertex_inputs(const AddressContext& context, const VertexDataState& state,
	                                 const InterleavedLayout& layout,
	                                 std::span<const ResolvedBlock> blocks, u32 first, u32 count,
	                                 bool indexed, bool produce_frame = true, bool defer_json = false);
	void try_visible_draw_candidate(const AddressContext& context, const VertexDataState& state,
	                                const InterleavedLayout& layout,
	                                std::span<const ResolvedBlock> blocks, u32 first, u32 count,
	                                PrimitiveType primitive, DrawCommand command, bool indexed);
	void finish_visible_draw_scan();
	void render_first_cpu_frame() { if (attempted_first_vertex_inputs_) build_first_cpu_frame(true); }
	bool has_visible_candidate() const { return visible_candidate_frame_.valid && visible_candidate_frame_.covered_pixels != 0; }
	bool has_frame_coverage() const
	{
		return has_visible_candidate() || (first_cpu_frame_.valid && first_cpu_frame_.covered_pixels != 0);
	}
	bool attempted_first_vertex_inputs() const { return attempted_first_vertex_inputs_; }
	void adopt_visible_candidate(const ShaderCapture& epoch, u64 draw_index);
	void set_epoch_scan_summary(u32 epochs, u64 candidates, bool budget_exhausted);
	void record_shader_epoch(const ShaderCapture& epoch, u64 draw_index, u32 first, u32 count,
	                         std::span<const ResolvedBlock> blocks);
	u32 candidate_attempts() const { return candidate_attempts_; }

	bool captured() const { return captured_; }
	const std::string& json() const { return json_; }
	// The frame most worth showing: the best visible draw candidate, or the
	// first CPU-reference frame when no visibility scan found one.
	const CpuRasterResult& presented_cpu_frame() const
	{
		return has_visible_candidate() ? visible_candidate_frame_ : first_cpu_frame_;
	}
	std::string first_cpu_frame_ppm() const;
	bool shader_state_stable_after_first_draw() const { return !post_capture_shader_mutation_; }
	bool shader_state_semantics_unchanged() const;
	void acknowledge_unchanged_shader_writes() { post_capture_shader_mutation_ = false; }

private:
	void build_json();
	void build_first_cpu_frame(bool produce_pixels = true);

	std::array<u32, kVertexProgramWords> vertex_program_{};
	std::bitset<kVertexProgramWords> vertex_program_valid_{};
	std::array<u32, kVertexProgramWords> snapshot_vertex_program_{};
	std::bitset<kVertexProgramWords> snapshot_vertex_program_valid_{};
	std::array<u32, kTransformConstantWords> constants_{};
	std::bitset<kTransformConstantWords> constants_valid_{};
	std::array<u32, kTransformConstantWords> snapshot_constants_{};
	std::bitset<kTransformConstantWords> snapshot_constants_valid_{};
	std::array<u8, kMaxFragmentBytes> fragment_program_{};
	u32 fragment_bytes_ = 0;
	std::array<u8, kMaxFragmentBytes> snapshot_fragment_program_{};
	u32 snapshot_fragment_bytes_ = 0;
	u32 vertex_program_words_ = 0;
	u32 snapshot_vertex_program_words_ = 0;
	u32 transform_program_load_ = 0;
	u32 transform_constant_load_ = 0;
	std::array<u32, 16> constant_load_values_{};
	std::array<u32, 4> viewport_offset_{};
	std::array<u32, 4> viewport_scale_{};
	PipelineState pipeline_state_;
	struct CapturedAttribute
	{
		u32 index = 0;
		u32 block_ea = 0;
		u32 stride = 0;
		u32 base_offset = 0;
		bool valid = false;
		std::string error;
		std::vector<std::array<float, 4>> values;
	};
	std::vector<CapturedAttribute> first_vertex_inputs_;
	u32 first_vertex_input_mask_ = 0;
	CpuRasterResult first_cpu_frame_;
	std::vector<std::array<float, 4>> first_cpu_clip_positions_;
	std::string first_cpu_frame_status_ = "not_attempted";
	CpuRasterResult visible_candidate_frame_;
	std::vector<std::array<float, 4>> visible_candidate_clip_positions_;
	std::string visible_candidate_status_ = "not_found";
	std::string visible_candidate_capture_json_;
	std::vector<std::string> shader_epoch_summaries_;
	u64 visible_candidate_draw_index_ = 0;
	u64 candidate_draw_index_ = 0;
	u32 candidate_attempts_ = 0;
	u32 shader_epochs_examined_ = 0;
	u64 draw_candidates_examined_ = 0;
	bool shader_epoch_budget_exhausted_ = false;
	u32 constant_load_writes_ = 0;
	u32 constant_method_writes_ = 0;
	u32 constant_load_values_count_ = 0;
	u32 transform_program_start_ = 0;
	u32 fragment_program_value_ = 0;
	u32 shader_control_ = 0;
	u32 input_mask_ = 0;
	u32 output_mask_ = 0;
	u32 snapshot_fragment_program_value_ = 0;
	u32 snapshot_shader_control_ = 0;
	u32 snapshot_input_mask_ = 0;
	u32 snapshot_output_mask_ = 0;
	u32 snapshot_transform_program_start_ = 0;
	u32 snapshot_surface_clip_horizontal_ = 0;
	u32 snapshot_surface_clip_vertical_ = 0;
	u32 snapshot_surface_format_ = 0;
	u32 snapshot_surface_pitch_a_ = 0;
	u32 snapshot_surface_color_a_offset_ = 0;
	u32 snapshot_scissor_horizontal_ = 0;
	u32 snapshot_scissor_vertical_ = 0;
	u32 snapshot_viewport_horizontal_ = 0;
	u32 snapshot_viewport_vertical_ = 0;
	std::array<u32, 4> snapshot_viewport_offset_{};
	std::array<u32, 4> snapshot_viewport_scale_{};
	TextureState snapshot_texture_state_{};
	// Retained so texture uploads can read guest memory when the CPU reference
	// frame is rebuilt after the draw has completed.
	AddressContext capture_context_{};
	u32 surface_clip_horizontal_ = 0;
	u32 surface_clip_vertical_ = 0;
	u32 surface_format_ = 0;
	u32 surface_pitch_a_ = 0;
	u32 surface_color_a_offset_ = 0;
	u32 scissor_horizontal_ = 0;
	u32 scissor_vertical_ = 0;
	u32 viewport_horizontal_ = 0;
	u32 viewport_vertical_ = 0;
	PrimitiveType first_primitive_ = PrimitiveType::points;
	DrawCommand first_draw_command_ = DrawCommand::none;
	u32 first_draw_range_count_ = 0;
	u64 first_draw_vertex_count_ = 0;
	bool saw_first_draw_ = false;
	bool attempted_first_vertex_inputs_ = false;
	bool saw_transform_start_ = false;
	bool saw_fragment_program_ = false;
	bool saw_shader_control_ = false;
	bool saw_input_mask_ = false;
	bool saw_output_mask_ = false;
	bool saw_constant_load_ = false;
	bool saw_surface_clip_horizontal_ = false;
	bool saw_surface_clip_vertical_ = false;
	bool saw_surface_format_ = false;
	bool saw_surface_pitch_a_ = false;
	bool saw_surface_color_a_offset_ = false;
	bool saw_scissor_horizontal_ = false;
	bool saw_scissor_vertical_ = false;
	bool saw_viewport_horizontal_ = false;
	bool saw_viewport_vertical_ = false;
	std::array<bool, 4> saw_viewport_offset_{};
	std::array<bool, 4> saw_viewport_scale_{};
	bool malformed_ = false;
	bool fragment_complete_ = false;
	bool captured_ = false;
	bool track_after_capture_ = false;
	bool post_capture_shader_mutation_ = false;
	u32 post_capture_mutation_method_ = 0xffffffffu;
	u32 post_capture_mutation_packet_method_ = 0xffffffffu;
	std::string json_;
};

} // namespace cellforge::rsx
