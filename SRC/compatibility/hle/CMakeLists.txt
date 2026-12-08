# Native replacement of guest functions by address (docs/function-replacement.md). Reusable: which
# addresses are hooked belongs to the executable's bindings in game/.
add_library(p3fes_hle STATIC src/function_hooks.cpp src/guest.cpp src/native_functions.cpp)
target_include_directories(p3fes_hle PUBLIC include PRIVATE src)
target_link_libraries(p3fes_hle PUBLIC p3fes_ee_state p3fes_guest_memory PRIVATE p3fes_warnings)
