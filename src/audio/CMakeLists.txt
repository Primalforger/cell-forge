add_library(cellforge_audio
    audio.cpp
)

target_include_directories(cellforge_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cellforge_audio PUBLIC cxx_std_20)
