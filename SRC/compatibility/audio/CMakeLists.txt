# Native sound compatibility (docs/sound-replacement.md): libsd state as its API exposes it.
# Reusable PS2 behaviour; no game addresses here.
add_library(p3fes_audio STATIC src/libsd.cpp)
target_include_directories(p3fes_audio PUBLIC include PRIVATE src)
target_link_libraries(p3fes_audio PRIVATE p3fes_warnings)
