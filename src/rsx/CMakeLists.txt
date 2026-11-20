add_library(cellforge_rsx
    fifo.cpp
    register_file.cpp
    draw_call.cpp
    command_processor.cpp
    dma_control.cpp
    vertex_fetch.cpp
    vertex_unpack.cpp
    vertex_stream.cpp
    vertex_data_registers.cpp
    interleaved_layout.cpp
    rsx_address.cpp
    vertex_data_state.cpp
    draw_pipeline.cpp
    diagnostics.cpp
    shader_capture.cpp
    fragment_program_decoder.cpp
    vertex_program_decoder.cpp
    shader_interpreter.cpp
    render_state.cpp
    texture.cpp
    cpu_rasterizer.cpp
    transform_rate.cpp
    index_span.cpp
    primitive_assembler.cpp
    draw_consumer.cpp
    vulkan_backend.cpp
)

target_include_directories(cellforge_rsx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cellforge_rsx PUBLIC cxx_std_20)

if(CELLFORGE_ENABLE_VULKAN AND CELLFORGE_VULKAN_AVAILABLE)
    target_link_libraries(cellforge_rsx PUBLIC Vulkan::Loader Vulkan::Headers)
    target_compile_definitions(cellforge_rsx PUBLIC CELLFORGE_ENABLE_VULKAN=1)
endif()




