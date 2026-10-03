add_library(cellforge_pad
    pad.cpp
    pad_device.cpp
)

target_include_directories(cellforge_pad PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_pad PUBLIC cellforge_device)
target_compile_features(cellforge_pad PUBLIC cxx_std_20)