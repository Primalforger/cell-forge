add_library(cellforge_audio
    audio.cpp
    audio_device.cpp
    guest_audio.cpp
    output.cpp
)

# Only sdl_audio.cpp includes SDL. The ring, resampler, and lifecycle are kept
# free of it so they can be tested against a fake device, and so a caller that
# never opens an audio device does not need to initialize SDL's audio subsystem.
target_link_libraries(cellforge_audio PUBLIC cellforge_device PRIVATE cellforge_kernel)
if(CELLFORGE_SDL_AVAILABLE)
    target_sources(cellforge_audio PRIVATE sdl_audio.cpp)
    target_link_libraries(cellforge_audio PRIVATE SDL3::SDL3)
endif()

target_include_directories(cellforge_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cellforge_audio PUBLIC cxx_std_20)
