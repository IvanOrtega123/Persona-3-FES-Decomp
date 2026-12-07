#include "support/test_framework.hpp"

#include "p3fes/graphics/gs_core.hpp"


using namespace p3fes;
using graphics::GsCore;
using graphics::Psm;
namespace gsreg = graphics::gsreg;

namespace {

// Context 1: 64-pixel-wide PSMCT32 frame at FBP 0, Z32 buffer at ZBP 0x40 pages, scissor 0..63,
// offset 0, no tests.
void setup(GsCore& gs)
{
    gs.writeRegister(gsreg::Frame_1, std::uint64_t{1} << 16);                       // FBW 1, CT32
    gs.writeRegister(gsreg::Zbuf_1, 0x40u | (std::uint64_t{0} << 24) | (1ull << 32)); // ZMSK
    gs.writeRegister(gsreg::Scissor_1, 0u | (63ull << 16) | (0ull << 32) | (63ull << 48));
    gs.writeRegister(gsreg::XyOffset_1, 0);
    gs.writeRegister(gsreg::Test_1, 0);
    gs.writeRegister(gsreg::PrModeCont, 1);
    gs.writeRegister(gsreg::ColClamp, 1);
}

std::uint64_t xyz(std::uint32_t x, std::uint32_t y, std::uint32_t z = 0)
{
    return (x * 16u) | (std::uint64_t{y * 16u} << 16) | (std::uint64_t{z} << 32);
}

std::uint32_t px(const GsCore& gs, std::uint32_t x, std::uint32_t y) { return gs.memory().readPixel(Psm::Ct32, 0, 1, x, y); }

} // namespace

TEST_CASE("raster: flat sprite covers [x0, x1) x [y0, y1) and obeys the scissor")
{
    GsCore gs;
    setup(gs);
    gs.writeRegister(gsreg::Scissor_1, 0u | (10ull << 16) | (0ull << 32) | (63ull << 48)); // x 0..10
    gs.writeRegister(gsreg::Prim, 6);
    gs.writeRegister(gsreg::Rgbaq, 0x80332211u);
    gs.writeRegister(gsreg::Xyz2, xyz(2, 3));
    gs.writeRegister(gsreg::Xyz2, xyz(20, 5));
    CHECK_EQ(px(gs, 2, 3), 0x80332211u);
    CHECK_EQ(px(gs, 10, 4), 0x80332211u);
    CHECK_EQ(px(gs, 11, 4), 0u); // scissored
    CHECK_EQ(px(gs, 2, 5), 0u);  // y1 exclusive
    CHECK_EQ(px(gs, 1, 3), 0u);
    CHECK_EQ(gs.pixelsWritten(), 9u * 2u);
}

TEST_CASE("raster: DECAL textured sprite copies the texture; alpha blend Cs*As + Cd*(1-As)")
{
    GsCore gs;
    setup(gs);
    // 4x4 PSMCT32 texture at TBP 0x100: texel (u, v) = u + 16 v.
    for (std::uint32_t v = 0; v < 4; ++v)
        for (std::uint32_t u = 0; u < 4; ++u) gs.memory().writePixel(Psm::Ct32, 0x100, 1, u, v, 0x80000000u | (u + 16u * v));
    const std::uint64_t tex0 = 0x100u | (1ull << 14) | (0ull << 20) | (2ull << 26) | (2ull << 30) | (1ull << 34) | (1ull << 35);
    gs.writeRegister(gsreg::Tex0_1, tex0);
    gs.writeRegister(gsreg::Clamp_1, 0);
    gs.writeRegister(gsreg::Prim, 6 | (1 << 4) | (1 << 8)); // sprite, TME, FST
    gs.writeRegister(gsreg::Rgbaq, 0x80808080u);
    gs.writeRegister(gsreg::Uv, 0);
    gs.writeRegister(gsreg::Xyz2, xyz(8, 8));
    gs.writeRegister(gsreg::Uv, (4u * 16u) | ((4u * 16u) << 16));
    gs.writeRegister(gsreg::Xyz2, xyz(12, 12));
    CHECK_EQ(px(gs, 8, 8) & 0xFFFFFFu, 0u);
    CHECK_EQ(px(gs, 11, 10) & 0xFFFFFFu, 3u + 32u);

    // Blend a 50% (A = 0x40) white sprite over black: (Cs - Cd) * As >> 7 + Cd = 0x7F.
    gs.writeRegister(gsreg::Alpha_1, 0 | (1u << 2) | (0u << 4) | (1u << 6));
    gs.writeRegister(gsreg::Prim, 6 | (1 << 6)); // sprite, ABE
    gs.writeRegister(gsreg::Rgbaq, 0x40FFFFFFu);
    gs.writeRegister(gsreg::Xyz2, xyz(30, 30));
    gs.writeRegister(gsreg::Xyz2, xyz(31, 31));
    CHECK_EQ(px(gs, 30, 30) & 0xFFu, 0x7Fu);
}

TEST_CASE("raster: triangles share an edge without gaps or overlap; depth test GEQUAL")
{
    GsCore gs;
    setup(gs);
    gs.writeRegister(gsreg::Alpha_1, 0 | (2u << 2) | (2u << 4) | (1u << 6)); // Cs*FIX(0)... add: A=Cs B=0 C=FIX D=Cd
    gs.writeRegister(gsreg::Alpha_1, 0 | (2u << 2) | (2u << 4) | (1u << 6) | (0x80ull << 32));
    // Two triangles forming the square (0,0)-(8,8), additive blend of 1: overlap would show 2.
    gs.writeRegister(gsreg::Prim, 3 | (1 << 6));
    gs.writeRegister(gsreg::Rgbaq, 0x80000001u);
    gs.writeRegister(gsreg::Xyz2, xyz(0, 0));
    gs.writeRegister(gsreg::Xyz2, xyz(8, 0));
    gs.writeRegister(gsreg::Xyz2, xyz(8, 8));
    gs.writeRegister(gsreg::Xyz2, xyz(0, 0));
    gs.writeRegister(gsreg::Xyz2, xyz(8, 8));
    gs.writeRegister(gsreg::Xyz2, xyz(0, 8));
    std::uint32_t ones = 0, other = 0;
    for (std::uint32_t y = 0; y < 10; ++y)
        for (std::uint32_t x = 0; x < 10; ++x) {
            const auto v = px(gs, x, y) & 0xFFu;
            if (v == 1) ++ones;
            else if (v != 0) ++other;
        }
    CHECK_EQ(ones, 64u);
    CHECK_EQ(other, 0u);

    // Depth: Z32 buffer, ZTE with GEQUAL; a nearer (smaller Z) sprite fails.
    GsCore d;
    setup(d);
    d.writeRegister(gsreg::Zbuf_1, 0x40u);                          // Z32, writes on
    d.writeRegister(gsreg::Test_1, (1ull << 16) | (2ull << 17));    // ZTE, GEQUAL
    d.writeRegister(gsreg::Prim, 6);
    d.writeRegister(gsreg::Rgbaq, 0x800000FFu);
    d.writeRegister(gsreg::Xyz2, xyz(0, 0, 100));
    d.writeRegister(gsreg::Xyz2, xyz(4, 4, 100));
    d.writeRegister(gsreg::Rgbaq, 0x8000FF00u);
    d.writeRegister(gsreg::Xyz2, xyz(0, 0, 50));
    d.writeRegister(gsreg::Xyz2, xyz(4, 4, 50));
    CHECK_EQ(px(d, 1, 1), 0x800000FFu);
    CHECK_EQ(d.memory().readPixel(Psm::Z32, 0x40 * 32, 1, 1, 1), 100u);
}

TEST_CASE("raster: T8 texture through a CSM1 CLUT loaded on TEX0 (CLD 1)")
{
    GsCore gs;
    setup(gs);
    // CLUT at CBP 0x200 (PSMCT32 16x16): index 0x13 lives at x = 3 | 8, y = 0 | 0... (bit 4 -> x+8).
    gs.memory().writePixel(Psm::Ct32, 0x200, 1, 3 + 8, 0, 0x80ABCDEFu);
    gs.memory().writePixel(Psm::T8, 0x300, 2, 0, 0, 0x13);
    const std::uint64_t tex0 = 0x300u | (2ull << 14) | (0x13ull << 20) | (1ull << 26) | (1ull << 30) | (1ull << 34) |
                               (1ull << 35) | (0x200ull << 37) | (1ull << 61);
    gs.writeRegister(gsreg::Tex0_1, tex0);
    gs.writeRegister(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    gs.writeRegister(gsreg::Uv, 0);
    gs.writeRegister(gsreg::Xyz2, xyz(0, 0));
    gs.writeRegister(gsreg::Uv, 16u | (16u << 16));
    gs.writeRegister(gsreg::Xyz2, xyz(1, 1));
    CHECK_EQ(px(gs, 0, 0), 0x80ABCDEFu);
}

TEST_CASE("raster: draw groups tally primitives and pixels by FRAME and TEX0")
{
    GsCore gs;
    setup(gs);
    gs.writeRegister(gsreg::Prim, 6);
    gs.writeRegister(gsreg::Xyz2, xyz(0, 0));
    gs.writeRegister(gsreg::Xyz2, xyz(4, 2));
    gs.writeRegister(gsreg::Xyz2, xyz(0, 0));
    gs.writeRegister(gsreg::Xyz2, xyz(1, 1));
    CHECK_EQ(gs.drawGroups().size(), 1u);
    const auto& g = gs.drawGroups().begin()->second;
    CHECK_EQ(g.primitives, 2u);
    CHECK_EQ(g.pixels, 9u);
    CHECK_EQ(g.fbw, 1u);
    CHECK(!g.textured);
}

TEST_CASE("raster: TEX1 MMAG bilinear blends the two nearest texel centres")
{
    GsCore gs;
    setup(gs);
    gs.memory().writePixel(Psm::Ct32, 0x100, 1, 0, 0, 0x80000000u);
    gs.memory().writePixel(Psm::Ct32, 0x100, 1, 1, 0, 0x800000FEu);
    const std::uint64_t tex0 = 0x100u | (1ull << 14) | (1ull << 26) | (1ull << 30) | (1ull << 34) | (1ull << 35); // 2x2, DECAL
    gs.writeRegister(gsreg::Tex0_1, tex0);
    gs.writeRegister(gsreg::Clamp_1, 1 | (1 << 2));
    gs.writeRegister(gsreg::Tex1_1, 1 | (1 << 5)); // LCM 1, K 0, MMAG linear
    gs.writeRegister(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    gs.writeRegister(gsreg::Uv, 16u | (8u << 16)); // u = 1.0, v = 0.5: halfway between texel 0 and 1
    gs.writeRegister(gsreg::Xyz2, xyz(0, 0));
    gs.writeRegister(gsreg::Uv, 32u | (8u << 16));
    gs.writeRegister(gsreg::Xyz2, xyz(1, 1));
    CHECK_EQ(px(gs, 0, 0) & 0xFFu, 0x7Fu);
    gs.writeRegister(gsreg::Tex1_1, 1); // nearest: texel 1
    gs.writeRegister(gsreg::Uv, 16u | (8u << 16));
    gs.writeRegister(gsreg::Xyz2, xyz(2, 0));
    gs.writeRegister(gsreg::Uv, 32u | (8u << 16));
    gs.writeRegister(gsreg::Xyz2, xyz(3, 1));
    CHECK_EQ(px(gs, 2, 0) & 0xFFu, 0xFEu);
}
