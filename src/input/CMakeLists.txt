add_library(cellforge_input
    convert.cpp
    input.cpp
    bridge.cpp
    sdl_controller.cpp
)

# The translation and the controller are kept free of SDL on purpose: they are the
# parts worth testing, and they should not need a controller or SDL's headers to
# be exercised. Only sdl_device_source.cpp includes SDL, and only it is linked
# against it, so a caller that never opens a gamepad does not drag SDL in.
if(CELLFORGE_SDL_AVAILABLE)
    target_sources(cellforge_input PRIVATE sdl_device_source.cpp)
    target_link_libraries(cellforge_input PRIVATE SDL3::SDL3)
endif()

target_include_directories(cellforge_input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cellforge_input PUBLIC cxx_std_20)
target_link_libraries(cellforge_input PUBLIC cellforge_pad)
