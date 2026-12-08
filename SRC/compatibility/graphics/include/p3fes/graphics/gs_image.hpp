// Debug views of GS local memory: a rectangle of a buffer converted to 8-bit RGBA, and a BMP
// encoding of it (docs/graphics-compatibility.md). Research instrument, not the renderer.
//
// Fact (GS User's Manual): PSMCT32 R 7:0, G 15:8, B 23:16, A 31:24; PSMCT24 the same without A;
// PSMCT16/16S R 4:0, G 9:5, B 14:10, A 15. Decisions for viewing: 5-bit channels are scaled by
// x8 (c << 3); indexed modes (T8/T4/8H/4HL/4HH) are shown as grey levels of the index (no CLUT
// lookup yet); Z modes as the low 24 bits read as colour.
#pragma once

#include "p3fes/graphics/gs_memory.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace p3fes::graphics {

struct RgbaImage {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba; // width * height * 4, top row first
};

[[nodiscard]] RgbaImage readRgba(const GsLocalMemory& mem, Psm psm, std::uint32_t bp, std::uint32_t bw,
                                 std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h);
// The picture the two read circuits produce (PCRTC merge), in frame-buffer pixels.
// `regs` are the privileged display registers by index: PMODE 0, SMODE2 2, DISPFB1 7, DISPLAY1 8,
// DISPFB2 9, DISPLAY2 10, BGCOLOR 14.
//
// Fact (GS User's Manual ch. 2, "PCRTC"): PMODE EN1 0, EN2 1, MMOD 5 (alpha from ALP, else from
// circuit 1's pixel), SLBG 7 (background is BGCOLOR, else circuit 2), ALP 15:8; circuit 1 is
// blended over the background with that alpha. DISPLAY: DX 11:0, DY 22:12, MAGH 26:23, MAGV
// 28:27, DW 43:32, DH 54:44 (in VCK units and lines); DISPFB: FBP 8:0, FBW 14:9, PSM 19:15,
// DBX 42:32, DBY 53:43.
// Hypotheses (PCSX2's merge): alpha = ALP / 255 with MMOD 1, pixel A / 128 (clamped to 1) with
// MMOD 0. Decisions: the output is W = (DW + 1) / (MAGH + 1) by H = (DH + 1) / (MAGV + 1) of the
// first enabled circuit, the other placed by its DX/DY difference in those units; interlaced
// field reading (SMODE2 FFMD) and the CRT scan are not simulated: the buffer lines are shown as
// they are (a progressive view).
[[nodiscard]] RgbaImage composeDisplay(const GsLocalMemory& mem, const std::uint64_t (&regs)[15]);
// The local-memory blocks composeDisplay reads with these registers, as up to two ranges of
// {first block, block count} (count 0 = unused; a range may wrap past the last block). A
// conservative cover, so a backend can read back only these blocks before composing.
struct BlockRange {
    std::uint32_t first = 0, count = 0;
};
[[nodiscard]] std::array<BlockRange, 2> displayBlocks(const std::uint64_t (&regs)[15]);
// 24-bit uncompressed BMP (alpha dropped).
[[nodiscard]] std::vector<std::uint8_t> encodeBmp(const RgbaImage& image);

} // namespace p3fes::graphics
