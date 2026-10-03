add_library(cellforge_device
    fnid.cpp
    device_registry.cpp
)

target_include_directories(cellforge_device PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_device PUBLIC cellforge_memory)
target_compile_features(cellforge_device PUBLIC cxx_std_20)