add_executable(cellforge_tests
    test_emulator.cpp
    common/differential_harness.h
    common/differential_harness_tests.cpp
    ppu/ppu_differential_harness.h
    spu/spu_differential_harness.h
    rsx/rsx_frame_compare.h
    emulator/system_loop_tests.cpp
    emulator/gcm_sample_tests.cpp
    emulator/prod02_interactive_frame_tests.cpp
    emulator/prod03_multi_path_evidence_tests.cpp
    emulator/compatibility_matrix_tests.cpp
    emulator/performance_stats_tests.cpp
    emulator/benchmark_profile_tests.cpp
    emulator/accelerator_fallback_tests.cpp
    emulator/backend_selection_tests.cpp
    emulator/prod05_execution_evidence_tests.cpp
    emulator/runtime_mode_tests.cpp
    emulator/execution_adapter_tests.cpp
    emulator/cpu_execution_baseline_tests.cpp
    emulator/vector_add_benchmark_tests.cpp
    emulator/vector_multiply_add_benchmark_tests.cpp
    emulator/matrix_vector_benchmark_tests.cpp
    emulator/spu_loop_benchmark_tests.cpp
    emulator/multi_program_benchmark_tests.cpp
    emulator/dma_compute_benchmark_tests.cpp
    emulator/branch_heavy_benchmark_tests.cpp
    emulator/synchronization_benchmark_tests.cpp
    emulator/kernel_shape_benchmark_tests.cpp
    emulator/workload_execution_interface_tests.cpp
    emulator/spu_ir_translation_tests.cpp
    emulator/cuda_result_comparison_tests.cpp
    emulator/cuda_workload_cost_model_tests.cpp
    emulator/workload_profile_tests.cpp
    emulator/workload_classifier_tests.cpp
    emulator/predicted_workload_cost_tests.cpp
    emulator/workload_execution_queue_tests.cpp
    emulator/workload_residency_tracker_tests.cpp
    emulator/workload_result_cache_tests.cpp
    emulator/game_profile_tests.cpp
    emulator/specialized_adapter_eligibility_tests.cpp
    emulator/portable_execution_tuning_tests.cpp
    emulator/experimental_workload_fallback_tests.cpp
    emulator/profiled_kernel_specialization_tests.cpp
    emulator/dynamic_kernel_generation_gate_tests.cpp
    emulator/prod06_cuda_safe_execution_tests.cpp
    emulator/prod07_automatic_workload_plan_tests.cpp
    emulator/prod08_cpu_only_build_validation_tests.cpp
    emulator/prod09_cli_documentation_parity_tests.cpp
    emulator/normal_boot_policy_tests.cpp
    emulator/ppu_dump_tests.cpp
    emulator/spu_dump_tests.cpp
    emulator/memory_dump_tests.cpp
    emulator/debug_tests.cpp
    debug/debug_trace_tests.cpp
    debug/replay_tests.cpp
    spu/spu_decoder_tests.cpp
    spu/spu_disassembler_tests.cpp

    spu/spu_arithmetic_tests.cpp
    spu/spu_branch_tests.cpp
    spu/spu_loadstore_tests.cpp
    spu/spu_float_tests.cpp
    spu/spu_loader_tests.cpp
    spu/spu_mfc_tests.cpp
    spu/spu_mmio_tests.cpp
    spu/spu_lifecycle_tests.cpp

    spu/spu_jit_tests.cpp
    ppu/ppu_decoder_tests.cpp
    ppu/ppu_disassembler_tests.cpp

    ppu/ppu_arithmetic_tests.cpp
    ppu/ppu_branch_tests.cpp
    ppu/ppu_loadstore_tests.cpp
    ppu/ppu_control_tests.cpp
    ppu/ppu_fp_tests.cpp
    ppu/ppu_jit_tests.cpp
    ppu/ppu_loader_tests.cpp
    ppu/far_jump_tests.cpp

    memory/mmio_tests.cpp
    memory/local_memory_tests.cpp
    memory/memory_dump_tests.cpp

    kernel/kernel_tests.cpp
    kernel/kernel_debug_tests.cpp
    kernel/kernel_thread_introspection_tests.cpp
    kernel/kernel_thread_tests.cpp
    kernel/kernel_sync_tests.cpp
    kernel/kernel_semaphore_tests.cpp
    kernel/kernel_rwlock_tests.cpp
    kernel/kernel_event_tests.cpp
    kernel/kernel_event_flag_tests.cpp
    kernel/kernel_lwmutex_tests.cpp
    kernel/kernel_lwcond_tests.cpp
    kernel/kernel_timer_tests.cpp
    kernel/kernel_interrupt_tests.cpp
    kernel/kernel_spu_tests.cpp
    kernel/kernel_process_tests.cpp
    kernel/kernel_process_spawn_tests.cpp
    kernel/kernel_memory_tests.cpp
    kernel/kernel_mmapper_tests.cpp
    kernel/kernel_memory_container_tests.cpp
    kernel/kernel_ppu_thread_lifecycle_tests.cpp
    kernel/kernel_ppu_thread_atexit_tests.cpp
    kernel/kernel_ppu_thread_tls_tests.cpp
    kernel/kernel_ppu_thread_trace_tests.cpp
    kernel/kernel_imports_tests.cpp
    kernel/kernel_gcm_tests.cpp
    kernel/kernel_console_tests.cpp
    kernel/kernel_fs_tests.cpp
    kernel/kernel_storage_tests.cpp
    kernel/kernel_save_data_tests.cpp
    kernel/kernel_prx_tests.cpp
    kernel/kernel_vm_tests.cpp
    kernel/kernel_game_tests.cpp
    rsx/rsx_fifo_tests.cpp
    rsx/rsx_register_tests.cpp
    rsx/rsx_command_processor_tests.cpp
    rsx/rsx_sync_tests.cpp
    rsx/rsx_dma_control_tests.cpp
    rsx/rsx_vertex_fetch_tests.cpp
    rsx/rsx_vertex_unpack_tests.cpp
    rsx/rsx_vertex_stream_tests.cpp
    rsx/rsx_primitive_assembler_tests.cpp
    rsx/rsx_draw_consumer_tests.cpp
    rsx/rsx_vertex_data_register_tests.cpp
    rsx/rsx_interleaved_layout_tests.cpp
    rsx/rsx_address_tests.cpp
    rsx/rsx_vertex_data_state_tests.cpp
    rsx/rsx_draw_pipeline_tests.cpp
    rsx/rsx_diagnostics_tests.cpp
    rsx/rsx_transform_rate_tests.cpp
    rsx/rsx_index_span_tests.cpp
    rsx/rsx_guest_memory_bridge_tests.cpp
    rsx/rsx_pipeline_integration_tests.cpp
    rsx/rsx_shader_decoder_tests.cpp
    rsx/rsx_cpu_rasterizer_tests.cpp
    rsx/rsx_render_state_tests.cpp
    rsx/rsx_texture_tests.cpp
    rsx/rsx_vulkan_backend_tests.cpp
    pad/pad_tests.cpp
    pad/pad_device_tests.cpp
    input/convert_tests.cpp
    input/bridge_tests.cpp
    input/sdl_backend_tests.cpp
    audio/audio_tests.cpp
    audio/audio_device_tests.cpp
    audio/audio_output_tests.cpp
    audio/guest_audio_tests.cpp
    loader/aes_tests.cpp
    loader/iso9660_tests.cpp
    loader/self_tests.cpp
    device/fnid_tests.cpp
    device/device_registry_tests.cpp
    device/guest_memory_tests.cpp
)

target_compile_definitions(cellforge_tests PRIVATE
    CELLFORGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/spu/data"
    CELLFORGE_PPU_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ppu/data"
    CELLFORGE_GCM_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../resources/rpcs3/bin/test"
    CELLFORGE_MATRIX_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
    CELLFORGE_BENCHMARK_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
    CELLFORGE_MATRIX_DOCS_PATH="${CMAKE_SOURCE_DIR}/docs/COMPATIBILITY.md"
)


target_link_libraries(cellforge_tests PRIVATE
    cellforge_core
    cellforge_loader
    ZLIB::ZLIB
    cellforge_memory
    cellforge_spu
    cellforge_ppu
    cellforge_kernel
    cellforge_rsx
    cellforge_pad
    cellforge_device
    cellforge_input
    cellforge_audio
    GTest::gtest_main
)

# SPU tests keep several 256-KiB SpuState frames live at once; MSVC's default
# 1-MiB exe stack is too small for that in Debug, so raise it for the binary.
if(MSVC)
    target_link_options(cellforge_tests PRIVATE /STACK:8388608)
endif()

include(GoogleTest)

set(CELLFORGE_DIFFERENTIAL_TEST_FILTER
    "PpuJit.Differential*:SpuJit.Differential*:RsxVulkanBackend.MatchesCpuReference*")
set(CELLFORGE_INTEGRATION_TEST_FILTER
    "Emulator.*:SystemLoop.*:DebugBoot.*:Rpcs3GcmSamples/*:RsxPipelineIntegration.*:InputBridge.*:Fixture.*:GuestAudioBridge.*:HostAudioOutput.*:Replay.*:CellAudioDevice.*:KernelBoot.*")
set(CELLFORGE_UNIT_TEST_FILTER_ALL
    "Aes.*:FarJump.*:Fnid.*:Iso9660.*:Self.*:PpuArithmetic.*:PpuBranch.*:PpuControl.*:PpuDecoder.*:PpuDisassembler.*:PpuFp.*:PpuLoadStore.*:PpuJit.*:SpuArithmetic.*:SpuBranch.*:SpuDecoder.*:SpuDisassembler.*:SpuFloat.*:SpuLoadStore.*:SpuJit.*:SpuVReg.*:InputClamp.*:InputConvertAxis.*:InputMotion.*:InputMultipliedInput.*:InputNormalizeDirectedInput.*:InputNormalizeStickInput.*:InputNormalizeTriggerInput.*:InputScaledAxisInput.*:InputScaledInput.*:InputSquircle.*:InputStickDeadzone.*:SdlMapping.*:SdlTranslate.*:RsxAddress.*:RsxFifoDecode.*:RsxRenderState.*:RsxShaderDecoderFixtures.*:RsxTexture.*:RsxMemoryBridge.*:DrawClause.*:IndexSpan.*:Interleaved.*:PrimitiveAssembler.*:TransformRateTest.*:VertexDataRegs.*:VertexFetch.*:VertexStream.*:VertexUnpack.*")
set(CELLFORGE_UNIT_TEST_FILTER
    "${CELLFORGE_UNIT_TEST_FILTER_ALL}-${CELLFORGE_DIFFERENTIAL_TEST_FILTER}")
set(CELLFORGE_COMPONENT_TEST_FILTER
    "*-${CELLFORGE_DIFFERENTIAL_TEST_FILTER}:${CELLFORGE_INTEGRATION_TEST_FILTER}:${CELLFORGE_UNIT_TEST_FILTER_ALL}")

gtest_discover_tests(cellforge_tests
    TEST_FILTER "${CELLFORGE_UNIT_TEST_FILTER}"
    PROPERTIES LABELS unit)
gtest_discover_tests(cellforge_tests
    TEST_FILTER "${CELLFORGE_COMPONENT_TEST_FILTER}"
    PROPERTIES LABELS component)
gtest_discover_tests(cellforge_tests
    TEST_FILTER "${CELLFORGE_INTEGRATION_TEST_FILTER}"
    PROPERTIES LABELS integration)
gtest_discover_tests(cellforge_tests
    TEST_FILTER "${CELLFORGE_DIFFERENTIAL_TEST_FILTER}"
    PROPERTIES LABELS differential)

add_custom_target(test_all
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_BINARY_DIR}" -C "$<CONFIG>" --output-on-failure
    DEPENDS cellforge_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
add_custom_target(test_unit
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_BINARY_DIR}" -C "$<CONFIG>" -L unit --output-on-failure
    DEPENDS cellforge_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
add_custom_target(test_component
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_BINARY_DIR}" -C "$<CONFIG>" -L component --output-on-failure
    DEPENDS cellforge_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
add_custom_target(test_integration
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_BINARY_DIR}" -C "$<CONFIG>" -L integration --output-on-failure
    DEPENDS cellforge_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
add_custom_target(test_differential
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_BINARY_DIR}" -C "$<CONFIG>" -L differential --output-on-failure
    DEPENDS cellforge_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")


