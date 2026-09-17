add_library(cellforge_ppu
    decoder.cpp
    interpreter.cpp
    jit/jit.cpp
    loader.cpp
)

target_include_directories(cellforge_ppu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_ppu PUBLIC cellforge_memory)
target_compile_features(cellforge_ppu PUBLIC cxx_std_20)