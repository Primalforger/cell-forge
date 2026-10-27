find_package(ZLIB REQUIRED)

add_library(cellforge_loader
    aes.cpp
    iso9660.cpp
    self.cpp
    self_app_keys.cpp
)

target_include_directories(cellforge_loader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(cellforge_loader PRIVATE ZLIB::ZLIB)
target_compile_features(cellforge_loader PUBLIC cxx_std_20)
