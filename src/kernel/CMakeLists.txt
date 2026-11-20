add_library(cellforge_kernel
    kernel.cpp
    imports.cpp
    vfs.cpp
)

target_include_directories(cellforge_kernel PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# cellforge_spu is here because sys_raw_spu_create owns a RawSPU: it allocates the
# SpuState and its register device, and attaches the device to the guest's MMIO
# slot (see PpuKernel::handle_raw_spu_create). cellforge_spu needs only
# cellforge_memory, so this adds an edge without creating a cycle.
#
# cellforge_device is the module-export surface sysPrxForUser registers into;
# the device library depends only on memory, so linking it here is a leaf edge,
# not a kernel <-> emulator cycle.
target_link_libraries(cellforge_kernel PUBLIC cellforge_memory cellforge_ppu cellforge_spu cellforge_device cellforge_rsx)
target_compile_features(cellforge_kernel PUBLIC cxx_std_20)
