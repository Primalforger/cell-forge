add_library(cellforge_pad
    pad.cpp
)

target_include_directories(cellforge_pad PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cellforge_pad PUBLIC cxx_std_20)
