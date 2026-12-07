// A Win32 window that presents frames through Direct3D 11 (docs/graphics-compatibility.md,
// "Live window", docs/platform-abstraction.md).
#pragma once

#include "p3fes/render/presenter.hpp"

#include <memory>
#include <string>

namespace p3fes::platform {

// Opens a window with a client area of `width` x `height` pixels. Nothing, with `error` set, when
// no Direct3D 11 device or window can be created.
std::unique_ptr<render::FramePresenter> openD3d11Window(const std::string& title, int width, int height,
                                                        std::string* error = nullptr);

} // namespace p3fes::platform
