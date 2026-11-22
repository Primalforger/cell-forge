cmake_minimum_required(VERSION 3.24)

project(cellforge
    VERSION 0.1.0
    DESCRIPTION "CellForge - PS3 emulator with hardware-adaptive execution"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CELLFORGE_ENABLE_TESTS "Build the test suite" ON)
option(CELLFORGE_ENABLE_CUDA "Enable the CUDA research adapter" OFF)
option(CELLFORGE_ENABLE_LLVM "Enable the LLVM-based JIT" OFF)
option(CELLFORGE_ENABLE_VULKAN "Enable the headless Vulkan graphics backend" ON)
option(CELLFORGE_ENABLE_SDL "Enable the SDL3 host interface" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(spdlog REQUIRED CONFIG)
find_package(fmt REQUIRED CONFIG)
find_package(ZLIB REQUIRED)

set(CELLFORGE_SDL_AVAILABLE OFF)
if(CELLFORGE_ENABLE_SDL)
    find_package(SDL3 CONFIG REQUIRED)
    set(CELLFORGE_SDL_AVAILABLE ON)
endif()

set(CELLFORGE_VULKAN_AVAILABLE OFF)
if(CELLFORGE_ENABLE_VULKAN)
    find_package(VulkanHeaders CONFIG QUIET)
    find_package(VulkanLoader CONFIG QUIET)
    if(TARGET Vulkan::Headers AND TARGET Vulkan::Loader)
        set(CELLFORGE_VULKAN_AVAILABLE ON)
        message(STATUS "CellForge: Vulkan backend enabled")
    else()
        message(STATUS "CellForge: Vulkan packages not found; Vulkan backend disabled")
    endif()
endif()

add_subdirectory(src/loader)
add_subdirectory(src/emulator)
add_subdirectory(src/memory)
add_subdirectory(src/device)
add_subdirectory(src/spu)
add_subdirectory(src/ppu)
add_subdirectory(src/kernel)
add_subdirectory(src/rsx)
add_subdirectory(src/pad)
add_subdirectory(src/input)
add_subdirectory(src/audio)

if(CELLFORGE_ENABLE_TESTS)
    enable_testing()
    find_package(GTest REQUIRED CONFIG)
    add_subdirectory(tests)
endif()