add_library(cellforge_input
    convert.cpp
    input.cpp
    bridge.cpp
)

target_include_directories(cellforge_input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cellforge_input PUBLIC cxx_std_20)
target_link_libraries(cellforge_input PUBLIC cellforge_pad)
