// The GS renderer on Direct3D 11 (docs/graphics-compatibility.md, "GPU renderer"): register
// writes go to a GsCore drawing through the backend and the local memory is checked against known
// answers. Runs on WARP (the software adapter) so it needs no GPU; one case uses the hardware.
#include "support/test_framework.hpp"

#include "p3fes/graphics/gs_core.hpp"
#include "p3fes/graphics/gs_gpu.hpp"
#include "p3fes/platform/d3d11_gs.hpp"

#include <cstring>
#include <iostream>
#include <string>
#include <utility>

using namespace p3fes;
using graphics::GsCore;
namespace gsreg = graphics::gsreg;

namespace {

// A GsCore drawing through the Direct3D 11 backend.
struct Gpu {
    GsCore gs;
    std::unique_ptr<graphics::GsGpu> backend;
    std::string error;
    platform::D3d11GsInfo info;
    // False (and the test passes) only when the machine has no Direct3D 11.1 device at all.
    bool open(bool warp = true)
    {
        backend = platform::openD3d11Gs(warp, &error, &info);
        if (!backend) {
            std::cout << "    " << error << '\n';
            CHECK(error.rfind("no Direct3D", 0) == 0); // anything else (shaders, ...) fails the test
            return false;
        }
        gs.setGpu(backend.get());
        return true;
    }
    void w(std::uint8_t a, std::uint64_t v) { gs.writeRegister(a, v); }
    // Pixels written straight into the core's memory (test set-up) are sent to the GPU.
    void sendMemory() { backend->uploadAll(gs.memory()); }
    const graphics::GsLocalMemory& mem()
    {
        backend->download(gs.memory());
        return gs.memory();
    }
    // FNV-1a 64 of the 4 MB local memory.
    std::uint64_t hash()
    {
        const auto& m = mem();
        std::uint64_t h = 0xcbf29ce484222325ull;
        for (std::uint32_t k = 0; k < graphics::kGsMemoryBytes / 4u; ++k) h = (h ^ m.word(k)) * 0x100000001b3ull;
        return h;
    }
    std::uint32_t px(std::uint32_t x, std::uint32_t y, std::uint32_t bw = 1) { return mem().readPixel(graphics::Psm::Ct32, 0, bw, x, y); }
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
void upload(Gpu& p, std::uint32_t dpsm, std::uint32_t dbp, std::uint32_t dbw, std::uint32_t x, std::uint32_t y,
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
    Gpu p;
    if (!p.open(warp)) return;
    std::cout << "    adapter: " << p.info.adapter << (p.info.rasterizerOrdered ? ", ROV" : ", no ROV")
              << (p.info.exactDivision ? ", double division" : ", float division") << '\n';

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

    // Known answers: FNV-1a 64 of the whole memory after each stage. They were taken on
    // 2026-12-07 while the software reference rasteriser (removed since) still ran next to the GPU
    // and both memories were identical word for word, on WARP and on an RTX 4060.
    struct Expected {
        const char* name;
        std::uint64_t hash;
    };
    int failures = 0;
    auto stage = [&](const Expected& e) {
        const std::uint64_t h = p.hash();
        if (h != e.hash) {
            std::cout << "    after " << e.name << ": hash 0x" << std::hex << h << ", expected 0x" << e.hash << std::dec << '\n';
            ++failures;
        }
    };
    stage({"uploads", 0x06dc20896b0a2669ull});
    // Gouraud triangle strip with depth.
    p.w(gsreg::Prim, 4 | (1 << 3));
    std::uint32_t seed = 77;
    for (int i = 0; i < 12; ++i) {
        p.w(gsreg::Rgbaq, rnd(seed) | 0x80000000u);
        p.w(gsreg::Xyz2, xyz(100 * 16 + 40 + rnd(seed) % (200 * 16), 50 * 16 + 24 + rnd(seed) % (150 * 16), rnd(seed) & 0xFFFFFF));
    }
    stage({"gouraud strip", 0x7d21841fb3cdbc48ull});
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
    stage({"T8 bilinear sprite", 0x97d99a5f3e77122eull});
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
    stage({"STQ triangle", 0x75f472c8edb56812ull});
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
    stage({"T4 sprite", 0x30537abb0dad7cd5ull});
    // Lines and points.
    p.w(gsreg::Test_1, 0);
    p.w(gsreg::Prim, 2 | (1 << 3));
    for (int i = 0; i < 6; ++i) {
        p.w(gsreg::Rgbaq, rnd(seed));
        p.w(gsreg::Xyz2, xyz(100 * 16 + rnd(seed) % (250 * 16), 50 * 16 + rnd(seed) % (170 * 16)));
    }
    stage({"lines", 0x53177d4d0766c3b2ull});
    p.w(gsreg::Prim, 0);
    for (int i = 0; i < 20; ++i) {
        p.w(gsreg::Rgbaq, rnd(seed));
        p.w(gsreg::Xyz2, xyz(100 * 16 + rnd(seed) % (250 * 16), 50 * 16 + rnd(seed) % (170 * 16)));
    }
    stage({"points", 0x3dafa86d0b63de28ull});
    // Local -> local copy (CT32), then a CT16 frame with FBMSK and a blended flat sprite.
    p.w(gsreg::BitBltBuf, 0u | (4ull << 16) | (0ull << 24) | (0x3000ull << 32) | (2ull << 48) | (0ull << 56));
    p.w(gsreg::TrxPos, 10u | (20ull << 16) | (3ull << 32) | (7ull << 48));
    p.w(gsreg::TrxReg, 100u | (60ull << 32));
    p.w(gsreg::TrxDir, 2);
    stage({"copy", 0x27668af9f517c16full});
    p.w(gsreg::Frame_1, 0x100u | (std::uint64_t{2} << 16) | (std::uint64_t{0x02} << 24) | (std::uint64_t{0x00FF00F8} << 32));
    p.w(gsreg::Prim, 6 | (1 << 6));
    p.w(gsreg::Rgbaq, 0x40FF8020u);
    p.w(gsreg::Xyz2, xyz(100 * 16 + 3, 50 * 16 + 3));
    p.w(gsreg::Xyz2, xyz(200 * 16 + 8, 120 * 16 + 8));

    CHECK(!p.gs.unsupported().has_value());
    std::cout << "    " << p.backend->drawCalls() << " draw calls\n";
    CHECK_EQ(failures, 0);
}

} // namespace

TEST_CASE("d3d11 gs (WARP): uploads, CLUT, sprites, triangles, lines, points and copies give the known memory")
{
    scenario(true);
}

TEST_CASE("d3d11 gs (hardware adapter, WARP when none): the same scenario")
{
    scenario(false);
}

// ---- Known answers from the GS manual's rules (ported from the removed software rasteriser's
// tests: same register writes, same expected pixels). ----

namespace {

using graphics::Psm;

// Context 1: 64-pixel-wide PSMCT32 frame at FBP 0, Z32 at ZBP 0x40 pages masked, scissor 0..63.
void setup(Gpu& g)
{
    g.w(gsreg::Frame_1, std::uint64_t{1} << 16);
    g.w(gsreg::Zbuf_1, 0x40u | (1ull << 32));
    g.w(gsreg::Scissor_1, 0u | (63ull << 16) | (0ull << 32) | (63ull << 48));
    g.w(gsreg::XyOffset_1, 0);
    g.w(gsreg::Test_1, 0);
    g.w(gsreg::PrModeCont, 1);
    g.w(gsreg::ColClamp, 1);
}

std::uint64_t pxyz(std::uint32_t x, std::uint32_t y, std::uint32_t z = 0) { return xyz(x * 16u, y * 16u, z); }

} // namespace

TEST_CASE("gs gpu: flat sprite covers [x0, x1) x [y0, y1) and obeys the scissor")
{
    Gpu g;
    if (!g.open()) return;
    setup(g);
    g.w(gsreg::Scissor_1, 0u | (10ull << 16) | (0ull << 32) | (63ull << 48));
    g.w(gsreg::Prim, 6);
    g.w(gsreg::Rgbaq, 0x80332211u);
    g.w(gsreg::Xyz2, pxyz(2, 3));
    g.w(gsreg::Xyz2, pxyz(20, 5));
    CHECK_EQ(g.px(2, 3), 0x80332211u);
    CHECK_EQ(g.px(10, 4), 0x80332211u);
    CHECK_EQ(g.px(11, 4), 0u); // scissored
    CHECK_EQ(g.px(2, 5), 0u);  // y1 exclusive
    CHECK_EQ(g.px(1, 3), 0u);
    std::uint32_t n = 0;
    for (std::uint32_t y = 0; y < 8; ++y)
        for (std::uint32_t x = 0; x < 24; ++x) n += g.px(x, y) != 0;
    CHECK_EQ(n, 9u * 2u);
}

TEST_CASE("gs gpu: DECAL textured sprite copies the texture; alpha blend Cs*As + Cd*(1-As)")
{
    Gpu g;
    if (!g.open()) return;
    setup(g);
    for (std::uint32_t v = 0; v < 4; ++v)
        for (std::uint32_t u = 0; u < 4; ++u) g.gs.memory().writePixel(Psm::Ct32, 0x100, 1, u, v, 0x80000000u | (u + 16u * v));
    g.sendMemory();
    g.w(gsreg::Tex0_1, 0x100u | (1ull << 14) | (0ull << 20) | (2ull << 26) | (2ull << 30) | (1ull << 34) | (1ull << 35));
    g.w(gsreg::Clamp_1, 0);
    g.w(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    g.w(gsreg::Rgbaq, 0x80808080u);
    g.w(gsreg::Uv, 0);
    g.w(gsreg::Xyz2, pxyz(8, 8));
    g.w(gsreg::Uv, (4u * 16u) | ((4u * 16u) << 16));
    g.w(gsreg::Xyz2, pxyz(12, 12));
    CHECK_EQ(g.px(8, 8) & 0xFFFFFFu, 0u);
    CHECK_EQ(g.px(11, 10) & 0xFFFFFFu, 3u + 32u);
    g.w(gsreg::Alpha_1, 0 | (1u << 2) | (0u << 4) | (1u << 6));
    g.w(gsreg::Prim, 6 | (1 << 6));
    g.w(gsreg::Rgbaq, 0x40FFFFFFu);
    g.w(gsreg::Xyz2, pxyz(30, 30));
    g.w(gsreg::Xyz2, pxyz(31, 31));
    CHECK_EQ(g.px(30, 30) & 0xFFu, 0x7Fu);
}

TEST_CASE("gs gpu: triangles share an edge without gaps or overlap; depth test GEQUAL")
{
    Gpu g;
    if (!g.open()) return;
    setup(g);
    g.w(gsreg::Alpha_1, 0 | (2u << 2) | (2u << 4) | (1u << 6) | (0x80ull << 32)); // Cs * 1 + Cd
    g.w(gsreg::Prim, 3 | (1 << 6));
    g.w(gsreg::Rgbaq, 0x80000001u);
    for (auto [x, y] : {std::pair{0u, 0u}, {8u, 0u}, {8u, 8u}, {0u, 0u}, {8u, 8u}, {0u, 8u}}) g.w(gsreg::Xyz2, pxyz(x, y));
    const auto& m = g.mem();
    std::uint32_t ones = 0, other = 0;
    for (std::uint32_t y = 0; y < 10; ++y)
        for (std::uint32_t x = 0; x < 10; ++x) {
            const auto v = m.readPixel(Psm::Ct32, 0, 1, x, y) & 0xFFu;
            if (v == 1) ++ones;
            else if (v != 0) ++other;
        }
    CHECK_EQ(ones, 64u);
    CHECK_EQ(other, 0u);

    Gpu d;
    if (!d.open()) return;
    setup(d);
    d.w(gsreg::Zbuf_1, 0x40u);                       // Z32, writes on
    d.w(gsreg::Test_1, (1ull << 16) | (2ull << 17)); // ZTE, GEQUAL
    d.w(gsreg::Prim, 6);
    d.w(gsreg::Rgbaq, 0x800000FFu);
    d.w(gsreg::Xyz2, pxyz(0, 0, 100));
    d.w(gsreg::Xyz2, pxyz(4, 4, 100));
    d.w(gsreg::Rgbaq, 0x8000FF00u);
    d.w(gsreg::Xyz2, pxyz(0, 0, 50));
    d.w(gsreg::Xyz2, pxyz(4, 4, 50));
    CHECK_EQ(d.px(1, 1), 0x800000FFu);
    CHECK_EQ(d.mem().readPixel(Psm::Z32, 0x40 * 32, 1, 1, 1), 100u);
}

TEST_CASE("gs gpu: T8 texture through a CSM1 CLUT loaded on TEX0 (CLD 1)")
{
    Gpu g;
    if (!g.open()) return;
    setup(g);
    g.gs.memory().writePixel(Psm::Ct32, 0x200, 1, 3 + 8, 0, 0x80ABCDEFu); // index 0x13: bit 4 -> x + 8
    g.gs.memory().writePixel(Psm::T8, 0x300, 2, 0, 0, 0x13);
    g.sendMemory();
    g.w(gsreg::Tex0_1, 0x300u | (2ull << 14) | (0x13ull << 20) | (1ull << 26) | (1ull << 30) | (1ull << 34) | (1ull << 35) |
                           (0x200ull << 37) | (1ull << 61));
    g.w(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    g.w(gsreg::Uv, 0);
    g.w(gsreg::Xyz2, pxyz(0, 0));
    g.w(gsreg::Uv, 16u | (16u << 16));
    g.w(gsreg::Xyz2, pxyz(1, 1));
    CHECK_EQ(g.px(0, 0), 0x80ABCDEFu);
}

TEST_CASE("gs gpu: TEX1 MMAG bilinear blends the two nearest texel centres")
{
    Gpu g;
    if (!g.open()) return;
    setup(g);
    g.gs.memory().writePixel(Psm::Ct32, 0x100, 1, 0, 0, 0x80000000u);
    g.gs.memory().writePixel(Psm::Ct32, 0x100, 1, 1, 0, 0x800000FEu);
    g.sendMemory();
    g.w(gsreg::Tex0_1, 0x100u | (1ull << 14) | (1ull << 26) | (1ull << 30) | (1ull << 34) | (1ull << 35));
    g.w(gsreg::Clamp_1, 1 | (1 << 2));
    g.w(gsreg::Tex1_1, 1 | (1 << 5));
    g.w(gsreg::Prim, 6 | (1 << 4) | (1 << 8));
    g.w(gsreg::Uv, 16u | (8u << 16));
    g.w(gsreg::Xyz2, pxyz(0, 0));
    g.w(gsreg::Uv, 32u | (8u << 16));
    g.w(gsreg::Xyz2, pxyz(1, 1));
    CHECK_EQ(g.px(0, 0) & 0xFFu, 0x7Fu);
    g.w(gsreg::Tex1_1, 1);
    g.w(gsreg::Uv, 16u | (8u << 16));
    g.w(gsreg::Xyz2, pxyz(2, 0));
    g.w(gsreg::Uv, 32u | (8u << 16));
    g.w(gsreg::Xyz2, pxyz(3, 1));
    CHECK_EQ(g.px(2, 0) & 0xFFu, 0xFEu);
}

TEST_CASE("gs gpu: local -> local copy moves the source rectangle")
{
    Gpu g;
    if (!g.open()) return;
    upload(g, 0x00, 0, 4, 0, 0, 256, 128, 32, 9);
    const graphics::GsLocalMemory before = g.mem();
    g.w(gsreg::BitBltBuf, 0u | (4ull << 16) | (0ull << 24) | (0x3000ull << 32) | (2ull << 48) | (0ull << 56));
    g.w(gsreg::TrxPos, 10u | (20ull << 16) | (3ull << 32) | (7ull << 48));
    g.w(gsreg::TrxReg, 100u | (60ull << 32));
    g.w(gsreg::TrxDir, 2);
    const auto& after = g.mem();
    std::uint32_t wrong = 0;
    for (std::uint32_t y = 0; y < 60; ++y)
        for (std::uint32_t x = 0; x < 100; ++x)
            wrong += after.readPixel(Psm::Ct32, 0x3000, 2, 3 + x, 7 + y) != before.readPixel(Psm::Ct32, 0, 4, 10 + x, 20 + y);
    CHECK_EQ(wrong, 0u);
    CHECK(before.readPixel(Psm::Ct32, 0, 4, 10, 20) != 0u);
}

TEST_CASE("gs gpu: single-pixel uploads land on the right page (regression: optimised shaders shifted odd pages)")
{
    Gpu g;
    if (!g.open()) return;
    for (std::uint32_t x : {0u, 8u, 64u, 72u, 128u, 200u}) {
        g.w(gsreg::BitBltBuf, std::uint64_t{4} << 48);
        g.w(gsreg::TrxPos, (std::uint64_t{x} << 32) | (std::uint64_t{x / 4u} << 48));
        g.w(gsreg::TrxReg, 1u | (1ull << 32));
        g.w(gsreg::TrxDir, 0);
        g.w(gsreg::HwReg, 0x1000u + x);
    }
    const auto& m = g.mem();
    for (std::uint32_t x : {0u, 8u, 64u, 72u, 128u, 200u}) CHECK_EQ(m.readPixel(Psm::Ct32, 0, 4, x, x / 4u), 0x1000u + x);
}
