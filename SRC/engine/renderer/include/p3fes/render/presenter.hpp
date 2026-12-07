// A host surface that shows finished frames (docs/graphics-compatibility.md, "Live window").
// Platform backends implement it (platform/windows/graphics: Direct3D 11); nothing here depends
// on an operating system or graphics API.
#pragma once

#include <cstdint>
#include <span>

namespace p3fes::render {

class FramePresenter {
public:
    virtual ~FramePresenter() = default;
    // Shows a width x height 8-bit RGBA picture (top row first), scaled to the surface with its
    // aspect ratio kept, and handles pending window events. False once the user closed the window.
    virtual bool present(std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba) = 0;
    [[nodiscard]] virtual std::uint64_t framesPresented() const = 0;
};

} // namespace p3fes::render
