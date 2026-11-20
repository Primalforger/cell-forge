add_library(cellforge_ppu
    decoder.cpp
    disassembler.cpp
    far_jump.cpp
    interpreter.cpp
    jit/jit.cpp
    loader.cpp
)

target_include_directories(cellforge_ppu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# cellforge_device supplies the registry that a far jump resolves against. It
# depends only on cellforge_memory, so this edge cannot cycle back into the PPU.
target_link_libraries(cellforge_ppu PUBLIC cellforge_memory cellforge_device)
target_compile_features(cellforge_ppu PUBLIC cxx_std_20)
