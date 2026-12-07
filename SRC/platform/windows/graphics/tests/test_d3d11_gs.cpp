// The Direct3D 11 GS backend against the software rasteriser: the same register writes go to a
// GsCore that rasterises in software and to one that only drives the GPU; the local memories
// must match word for word. Runs on WARP (the software adapter) so it needs no GPU.
#include "support/test_framework.hpp"

#include "p3fes/graphics/gs_core.hpp"
#include "p3fes/graphics/gs_gpu.hpp"
#include "p3fes/platform/d3d11_gs.hpp"

#include <cstring>
#include <iostream>
#include <string>

using namespace p3fes;
using graphics::GsCore;
namespace gsreg = graphics::gsreg;

namespace {

struct Pair {
    GsCore sw, gpu;
    std::unique_ptr<graphics::GsGpu> backend;
    void w(std::uint8_t a, std::uint64_t v)
    {
        sw.writeRegister(a, v);
        gpu.writeRegister(a, v);
    }
    // Number of 32-bit words that differ.
    std::uint32_t diff()
    {
        backend->download(gpu.memory());
        std::uint32_t n = 0, first = 0;
        for (std::uint32_t i = 0; i < graphics::kGsMemoryBytes / 4u; ++i)
            if (sw.memory().word(i) != gpu.memory().word(i) && n++ == 0) first = i;
        if (n) std::cout << "    first difference at word " << first << ": sw " << std::hex << sw.memory().word(first)
                         << " gpu " << gpu.memory().word(first) << std::dec << '\n';
        for (std::uint32_t y = 0; y < 224 && n; y += 37) {
            std::string a, b;
            for (std::uint32_t x = 0; x < 256; x += 2) {
                a += sw.memory().readPixel(graphics::Psm::Ct32, 0, 4, x, y) ? '#' : '.';
                b += gpu.memory().readPixel(graphics::Psm::Ct32, 0, 4, x, y) ? '#' : '.';
            }
            std::cout << "      y" << y << " sw  " << a << "\n      y" << y << " gpu " << b << "\n";
        }
        int shown = 0;
        for (std::uint32_t y = 0; y < 224 && shown < 6; ++y)
            for (std::uint32_t x = 0; x < 256 && shown < 6; ++x) {
                const auto a = sw.memory().readPixel(graphics::Psm::Ct32, 0, 4, x, y), b = gpu.memory().readPixel(graphics::Psm::Ct32, 0, 4, x, y);
                if (a != b && ++shown) std::cout << "      (" << x << ", " << y << ") sw " << std::hex << a << " gpu " << b << std::dec << '\n';
            }
        return n;
    }
};

std::uint64_t xyz(std::uint32_t x16, std::uint32_t y16, std::uint32_t z = 0)
{
    return x16 | (std::uint64_t{y16} << 16) | (std::uint64_t{z} << 32);
}

std::uint32_t rnd(std::uint32_t& s)
{
    s = s * 1664525u + 1013904223u;
    return s >> 8;
}

// Host -> local transfer of `count` pixels of `bitsPerPixel` with pseudo-random values.
void upload(Pair& p, std::uint32_t dpsm, std::uint32_t dbp, std::uint32_t dbw, std::uint32_t x, std::uint32_t y,
            std::uint32_t w, std::uint32_t h, unsigned bitsPerPixel, std::uint32_t seed)
{
    p.w(gsreg::BitBltBuf, (std::uint64_t{dbp} << 32) | (std::uint64_t{dbw} << 48) | (std::uint64_t{dpsm} << 56));
    p.w(gsreg::TrxPos, (std::uint64_t{x} << 32) | (std::uint64_t{y} << 48));
    p.w(gsreg::TrxReg, w | (std::uint64_t{h} << 32));
    p.w(gsreg::TrxDir, 0);
    const std::uint64_t totalBits = std::uint64_t{w} * h * bitsPerPixel;
    for (std::uint64_t b = 0; b < totalBits; b += 64)
        p.w(gsreg::HwReg, (std::uint64_t{rnd(seed)} << 40) ^ (std::uint64_t{rnd(seed)} << 16) ^ rnd(seed));
}

} // namespace

namespace {

void scenario(bool warp)
{
    std::string error;
    platform::D3d11GsInfo info;
    Pair p;
    p.backend = platform::openD3d11Gs(warp, &error, &info);
    if (!p.backend) {
        std::cout << "    " << error << '\n';
        CHECK(error.rfind("no Direct3D", 0) == 0); // only a missing device skips the test
        return;
    }
    std::cout << "    adapter: " << info.adapter << (info.rasterizerOrdered ? " (ROV)" : " (no ROV)") << '\n';
    p.gpu.setRasterise(false);
    p.gpu.setGpu(p.backend.get());

    // CT32 frame 256 wide at FBP 0, Z24 at ZBP 0x80 pages (block 0x1000), GEQUAL.
    p.w(gsreg::Frame_1, std::uint64_t{4} << 16);
    p.w(gsreg::Zbuf_1, 0x80u | (std::uint64_t{1} << 24));
    p.w(gsreg::Test_1, (1u << 16) | (2u << 17));
    p.w(gsreg::Scissor_1, 0u | (255ull << 16) | (0ull << 32) | (223ull << 48));
    p.w(gsreg::XyOffset_1, (std::uint64_t{100 * 16} << 32) | (50 * 16));
    p.w(gsreg::PrModeCont, 1);
    p.w(gsreg::ColClamp, 1);
    p.w(gsreg::Texa, 0x80u | (std::uint64_t{0x40} << 32));

    // Textures: 16x16 T8 at TBP 0x2000 with a CT32 CLUT at 0x2100; 32x32 CT16 at 0x2200; 64x16 T4
    // at 0x2400 with a CT16 CLUT at 0x2500.
    upload(p, 0x13, 0x2000, 1, 0, 0, 16, 16, 8, 1);
    upload(p, 0x00, 0x2100, 1, 0, 0, 16, 16, 32, 2);
    upload(p, 0x02, 0x2200, 1, 0, 0, 32, 32, 16, 3);
    upload(p, 0x14, 0x2400, 1, 0, 0, 64, 16, 4, 4);
    upload(p, 0x02, 0x2500, 1, 0, 0, 8, 2, 16, 5);

    std::uint32_t total = 0;
    auto stage = [&](const char* name) {
        const std::uint32_t d = p.diff();
        if (d) std::cout << "    after " << name << ": " << d << " differing words\n";
        total += d;
        p.gpu.memory() = p.sw.memory(); // each stage is compared on its own
        p.backend->uploadAll(p.sw.memory());
    };
    stage("uploads");
    stage("memory reset");
    // Gouraud triangle strip with depth.
    p.w(gsreg::Prim, 4 | (1 << 3));
    std::uint32_t seed = 77;
    for (int i = 0; i < 12; ++i) {
        p.w(gsreg::Rgbaq, rnd(seed) | 0x80000000u);
        p.w(gsreg::Xyz2, xyz(100 * 16 + 40 + rnd(seed) % (200 * 16), 50 * 16 + 24 + rnd(seed) % (150 * 16), rnd(seed) & 0xFFFFFF));
    }
    stage("gouraud strip");
    // T8 sprite through the CLUT (CLD 1), bilinear, FST.
    p.w(gsreg::Tex0_1, 0x2000u | (1ull << 14) | (0x13ull << 20) | (4ull << 26) | (4ull << 30) | (1ull << 34) |
                           (0ull << 35) | (0x2100ull << 37) | (0ull << 51) | (1ull << 61));
    p.w(gsreg::Tex1_1, (1u << 5) | (1u << 6));
    p.w(gsreg::Clamp_1, 0);
    p.w(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    p.w(gsreg::Rgbaq, 0x80808080u | (std::uint64_t{0x3F800000} << 32));
    p.w(gsreg::Uv, 0);
    p.w(gsreg::Xyz2, xyz(110 * 16, 60 * 16, 0xFFFFFF));
    p.w(gsreg::Uv, (16u * 16u) | ((16u * 16u) << 16));
    p.w(gsreg::Xyz2, xyz(170 * 16, 120 * 16, 0xFFFFFF));
    stage("T8 bilinear sprite");
    // STQ triangle with the CT16 texture, nearest, MODULATE, alpha blending.
    p.w(gsreg::Tex0_1, 0x2200u | (1ull << 14) | (0x02ull << 20) | (5ull << 26) | (5ull << 30) | (1ull << 34));
    p.w(gsreg::Tex1_1, 0);
    p.w(gsreg::Alpha_1, 0 | (1u << 2) | (0u << 4) | (1u << 6));
    p.w(gsreg::Prim, 3 | (1 << 3) | (1 << 4) | (1 << 6));
    const float st[3][3] = {{0.0f, 0.0f, 1.0f}, {2.0f, 0.25f, 2.0f}, {0.5f, 1.5f, 1.0f}};
    const std::uint32_t xy[3][2] = {{120, 70}, {300, 90}, {180, 250}};
    for (int i = 0; i < 3; ++i) {
        std::uint32_t q, s, t;
        std::memcpy(&q, &st[i][2], 4);
        std::memcpy(&s, &st[i][0], 4);
        std::memcpy(&t, &st[i][1], 4);
        p.w(gsreg::St, s | (std::uint64_t{t} << 32));
        p.w(gsreg::Rgbaq, (0x60u << 24 | 0x80A0C0u) | (std::uint64_t{q} << 32));
        p.w(gsreg::Xyz2, xyz(xy[i][0] * 16 + 5, xy[i][1] * 16 + 9, 0x800000));
    }
    stage("STQ triangle");
    // T4 sprite with a CT16 CLUT (CSA 1, CLD 1), region repeat, DECAL, alpha test GREATER with FB_ONLY.
    p.w(gsreg::Tex0_1, 0x2400u | (1ull << 14) | (0x14ull << 20) | (6ull << 26) | (4ull << 30) | (1ull << 34) |
                           (1ull << 35) | (0x2500ull << 37) | (0x02ull << 51) | (1ull << 56) | (1ull << 61));
    p.w(gsreg::Clamp_1, 3u | (3u << 2) | (0x1Fu << 4) | (0x20ull << 14) | (0x0Full << 24) | (0ull << 34));
    p.w(gsreg::Test_1, 1u | (6u << 1) | (0x50u << 4) | (1u << 12) | (1u << 16) | (1u << 17));
    p.w(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    p.w(gsreg::Uv, 3 * 16);
    p.w(gsreg::Xyz2, xyz(200 * 16, 150 * 16, 5));
    p.w(gsreg::Uv, (99u * 16u) | ((40u * 16u) << 16));
    p.w(gsreg::Xyz2, xyz(296 * 16, 190 * 16, 5));
    stage("T4 sprite");
    // Lines and points.
    p.w(gsreg::Test_1, 0);
    p.w(gsreg::Prim, 2 | (1 << 3));
    for (int i = 0; i < 6; ++i) {
        p.w(gsreg::Rgbaq, rnd(seed));
        p.w(gsreg::Xyz2, xyz(100 * 16 + rnd(seed) % (250 * 16), 50 * 16 + rnd(seed) % (170 * 16)));
    }
    stage("lines");
    p.w(gsreg::Prim, 0);
    for (int i = 0; i < 20; ++i) {
        p.w(gsreg::Rgbaq, rnd(seed));
        p.w(gsreg::Xyz2, xyz(100 * 16 + rnd(seed) % (250 * 16), 50 * 16 + rnd(seed) % (170 * 16)));
    }
    stage("points");
    // Local -> local copy (CT32), then a CT16 frame with FBMSK and a blended flat sprite.
    p.w(gsreg::BitBltBuf, 0u | (4ull << 16) | (0ull << 24) | (0x3000ull << 32) | (2ull << 48) | (0ull << 56));
    p.w(gsreg::TrxPos, 10u | (20ull << 16) | (3ull << 32) | (7ull << 48));
    p.w(gsreg::TrxReg, 100u | (60ull << 32));
    p.w(gsreg::TrxDir, 2);
    stage("copy");
    p.w(gsreg::Frame_1, 0x100u | (std::uint64_t{2} << 16) | (std::uint64_t{0x02} << 24) | (std::uint64_t{0x00FF00F8} << 32));
    p.w(gsreg::Prim, 6 | (1 << 6));
    p.w(gsreg::Rgbaq, 0x40FF8020u);
    p.w(gsreg::Xyz2, xyz(100 * 16 + 3, 50 * 16 + 3));
    p.w(gsreg::Xyz2, xyz(200 * 16 + 8, 120 * 16 + 8));

    CHECK(!p.sw.unsupported().has_value());
    CHECK(!p.gpu.unsupported().has_value());
    CHECK(p.sw.pixelsWritten() > 10000u);
    stage("CT16 frame");
    std::cout << "    " << total << " differing words, " << p.backend->drawCalls() << " draw calls\n";
    CHECK_EQ(total, 0u);
}

} // namespace

TEST_CASE("d3d11 gs (WARP): uploads, CLUT, sprites, triangles, lines, points and copies match the software rasteriser")
{
    scenario(true);
}

TEST_CASE("d3d11 gs (hardware adapter, WARP when none): the same scenario")
{
    scenario(false);
}

TEST_CASE("d3d11 gs: a flat sprite and a gouraud triangle with depth, after a reset of the memory")
{
    std::string error;
    Pair p;
    p.backend = platform::openD3d11Gs(true, &error);
    if (!p.backend) {
        CHECK(error.rfind("no Direct3D", 0) == 0);
        return;
    }
    p.gpu.setRasterise(false);
    p.gpu.setGpu(p.backend.get());
    upload(p, 0x13, 0x2000, 1, 0, 0, 16, 16, 8, 1);
    p.w(gsreg::Frame_1, std::uint64_t{4} << 16);
    p.w(gsreg::Zbuf_1, 0x80u | (std::uint64_t{1} << 24));
    p.w(gsreg::Test_1, (1u << 16) | (2u << 17));
    p.w(gsreg::Scissor_1, 0u | (255ull << 16) | (0ull << 32) | (223ull << 48));
    p.w(gsreg::XyOffset_1, (std::uint64_t{100 * 16} << 32) | (50 * 16));
    p.w(gsreg::PrModeCont, 1);
    p.w(gsreg::ColClamp, 1);
    p.backend->download(p.gpu.memory());
    p.backend->uploadAll(p.sw.memory());
    p.w(gsreg::Prim, 6);
    p.w(gsreg::Rgbaq, 0x80112233u);
    p.w(gsreg::Xyz2, xyz(52 * 16, 103 * 16));
    p.w(gsreg::Xyz2, xyz(55 * 16, 104 * 16));
    p.w(gsreg::Prim, 3 | (1 << 3));
    p.w(gsreg::Xyz2, xyz(60 * 16, 110 * 16, 100));
    p.w(gsreg::Rgbaq, 0x80332211u);
    p.w(gsreg::Xyz2, xyz(70 * 16, 112 * 16, 5000));
    p.w(gsreg::Xyz2, xyz(64 * 16, 118 * 16, 0xFFFFFF));
    CHECK_EQ(p.diff(), 0u);
}

TEST_CASE("d3d11 gs: local -> local copy")
{
    std::string error;
    Pair p;
    p.backend = platform::openD3d11Gs(true, &error);
    if (!p.backend) {
        CHECK(error.rfind("no Direct3D", 0) == 0);
        return;
    }
    p.gpu.setRasterise(false);
    p.gpu.setGpu(p.backend.get());
    upload(p, 0x00, 0, 4, 0, 0, 256, 128, 32, 9);
    CHECK_EQ(p.diff(), 0u);
    p.w(gsreg::BitBltBuf, 0u | (4ull << 16) | (0ull << 24) | (0x3000ull << 32) | (2ull << 48) | (0ull << 56));
    p.w(gsreg::TrxPos, 10u | (20ull << 16) | (3ull << 32) | (7ull << 48));
    p.w(gsreg::TrxReg, 100u | (60ull << 32));
    p.w(gsreg::TrxDir, 2);
    CHECK_EQ(p.diff(), 0u);
}

TEST_CASE("d3d11 gs: single-pixel uploads land on the right page (regression: optimised shaders shifted odd pages)")
{
    std::string error;
    Pair p;
    p.backend = platform::openD3d11Gs(true, &error);
    if (!p.backend) {
        CHECK(error.rfind("no Direct3D", 0) == 0);
        return;
    }
    p.gpu.setRasterise(false);
    p.gpu.setGpu(p.backend.get());
    for (std::uint32_t x : {0u, 8u, 64u, 72u, 128u, 200u}) {
        p.w(gsreg::BitBltBuf, (std::uint64_t{4} << 48));
        p.w(gsreg::TrxPos, (std::uint64_t{x} << 32) | (std::uint64_t{x / 4u} << 48));
        p.w(gsreg::TrxReg, 1u | (1ull << 32));
        p.w(gsreg::TrxDir, 0);
        p.w(gsreg::HwReg, 0x1000u + x);
    }
    CHECK_EQ(p.diff(), 0u);
}
