add_library(cellforge_core
    emulator.cpp
    devices.cpp
    system_loop.cpp
)

target_include_directories(cellforge_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_core PUBLIC spdlog::spdlog fmt::fmt cellforge_device cellforge_ppu cellforge_pad)
target_link_libraries(cellforge_core PRIVATE cellforge_loader cellforge_memory cellforge_spu cellforge_kernel cellforge_audio)
target_compile_features(cellforge_core PUBLIC cxx_std_20)

set(CELLFORGE_BUILD_CUDA_VALUE 0)
if(CELLFORGE_ENABLE_CUDA)
    set(CELLFORGE_BUILD_CUDA_VALUE 1)
endif()
set(CELLFORGE_BUILD_LLVM_VALUE 0)
if(CELLFORGE_ENABLE_LLVM)
    set(CELLFORGE_BUILD_LLVM_VALUE 1)
endif()
set(CELLFORGE_BUILD_VULKAN_VALUE 0)
if(CELLFORGE_VULKAN_AVAILABLE)
    set(CELLFORGE_BUILD_VULKAN_VALUE 1)
endif()
set(CELLFORGE_BUILD_SDL_VALUE 0)
if(CELLFORGE_SDL_AVAILABLE)
    set(CELLFORGE_BUILD_SDL_VALUE 1)
endif()

target_compile_definitions(cellforge_core PUBLIC
    CELLFORGE_VERSION="${PROJECT_VERSION}"
    CELLFORGE_BUILD_TYPE="$<CONFIG>"
    CELLFORGE_BUILD_CUDA=${CELLFORGE_BUILD_CUDA_VALUE}
    CELLFORGE_BUILD_LLVM=${CELLFORGE_BUILD_LLVM_VALUE}
    CELLFORGE_BUILD_VULKAN=${CELLFORGE_BUILD_VULKAN_VALUE}
    CELLFORGE_BUILD_SDL=${CELLFORGE_BUILD_SDL_VALUE})

add_executable(cellforge main.cpp)
target_link_libraries(cellforge PRIVATE cellforge_core cellforge_audio cellforge_input)
if(CELLFORGE_SDL_AVAILABLE)
    target_sources(cellforge PRIVATE sdl_frame_presenter.cpp)
    target_link_libraries(cellforge PRIVATE SDL3::SDL3)
endif()