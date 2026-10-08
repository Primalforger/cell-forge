add_library(cellforge_spu
    interpreter.cpp
    jit/jit.cpp
    loader.cpp
    mfc.cpp
    mmio.cpp
)

target_include_directories(cellforge_spu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_spu PUBLIC cellforge_memory)
target_compile_features(cellforge_spu PUBLIC cxx_std_20)
set(ir_sources
  ir/spu_ir.cpp
  ir/spu_ir_xlat.cpp
)
target_sources(cellforge_spu PRIVATE ${ir_sources})
