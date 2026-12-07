// The GS on the GPU through Direct3D 11 (docs/graphics-compatibility.md, "GPU renderer").
#pragma once

#include "p3fes/graphics/gs_gpu.hpp"

#include <memory>
#include <string>

namespace p3fes::platform {

struct D3d11GsInfo {
    std::string adapter;        // adapter description
    bool rasterizerOrdered = false; // ROVs: primitives are batched; without them one draw per primitive
    bool exactDivision = false;     // double division in shaders: bit-exact with the software rasteriser
};

// A GsGpu backend on a Direct3D 11.1 device (WARP, the software adapter, when `warp` is set or no
// hardware device fits). Nothing, with `error` set, when no device or shader can be created.
std::unique_ptr<graphics::GsGpu> openD3d11Gs(bool warp, std::string* error = nullptr, D3d11GsInfo* info = nullptr);

} // namespace p3fes::platform
