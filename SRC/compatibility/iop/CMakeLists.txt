# IOP high-level emulation: SIF and RPC servers (docs/iop-hle.md). PS2-specific; game-specific
# services, if ever needed, belong in game/, not here.
add_library(p3fes_iop STATIC src/sif.cpp)
target_include_directories(p3fes_iop PUBLIC include PRIVATE src)
target_link_libraries(p3fes_iop PUBLIC p3fes_ee_kernel p3fes_dmac p3fes_guest_memory PRIVATE p3fes_warnings)
