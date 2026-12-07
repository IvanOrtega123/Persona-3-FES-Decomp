// Debug views of GS local memory: a rectangle of a buffer converted to 8-bit RGBA, and a BMP
// encoding of it (docs/graphics-compatibility.md). Research instrument, not the renderer.
//
// Fact (GS User's Manual): PSMCT32 R 7:0, G 15:8, B 23:16, A 31:24; PSMCT24 the same without A;
// PSMCT16/16S R 4:0, G 9:5, B 14:10, A 15. Decisions for viewing: 5-bit channels are scaled by
// x8 (c << 3); indexed modes (T8/T4/8H/4HL/4HH) are shown as grey levels of the index (no CLUT
// lookup yet); Z modes as the low 24 bits read as colour.
#pragma once

#include "p3fes/graphics/gs_memory.hpp"

#include <cstdint>
#include <vector>

namespace p3fes::graphics {

struct RgbaImage {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba; // width * height * 4, top row first
};

[[nodiscard]] RgbaImage readRgba(const GsLocalMemory& mem, Psm psm, std::uint32_t bp, std::uint32_t bw,
                                 std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h);
// 24-bit uncompressed BMP (alpha dropped).
[[nodiscard]] std::vector<std::uint8_t> encodeBmp(const RgbaImage& image);

} // namespace p3fes::graphics
