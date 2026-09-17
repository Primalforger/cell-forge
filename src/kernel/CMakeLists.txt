add_library(cellforge_kernel
    kernel.cpp
)

target_include_directories(cellforge_kernel PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_kernel PUBLIC cellforge_memory cellforge_ppu)
target_compile_features(cellforge_kernel PUBLIC cxx_std_20)