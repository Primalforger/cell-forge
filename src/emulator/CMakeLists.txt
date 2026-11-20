add_library(cellforge_core
    emulator.cpp
    devices.cpp
    system_loop.cpp
)

target_include_directories(cellforge_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_core PUBLIC spdlog::spdlog fmt::fmt cellforge_device cellforge_ppu cellforge_pad)
target_link_libraries(cellforge_core PRIVATE cellforge_loader cellforge_memory cellforge_spu cellforge_kernel cellforge_audio)
target_compile_features(cellforge_core PUBLIC cxx_std_20)

target_compile_definitions(cellforge_core PUBLIC
    CELLFORGE_VERSION="${PROJECT_VERSION}")

find_package(SDL3 CONFIG REQUIRED)

add_executable(cellforge
    main.cpp
    sdl_frame_presenter.cpp
)

target_link_libraries(cellforge PRIVATE cellforge_core cellforge_audio cellforge_input SDL3::SDL3)