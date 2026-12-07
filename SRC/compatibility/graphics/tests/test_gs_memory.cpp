#include "support/test_framework.hpp"

#include "p3fes/graphics/gs_memory.hpp"

#include <set>

using namespace p3fes;
using graphics::GsLocalMemory;
using graphics::Psm;

TEST_CASE("gs memory: pixel addresses follow the documented block and column orders")
{
    // PSMCT32: words 0,1 are pixels (0,0),(1,0); (0,1) is word 2; block 1 is right of block 0.
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 0, 0), 0u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 1, 0), 1u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 0, 1), 2u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 2, 0), 4u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 8, 0), 64u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 0, 8), 128u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 16, 0), 4u * 64u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 63, 31), 32u * 64u - 1u);
    // Next page: below (BW = 1 page per row) and the base pointer adds whole blocks.
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 1, 0, 32), 2048u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 0, 2, 64, 0), 2048u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 3, 1, 0, 0), 3u * 64u);
    // PSMCT16: pixel (8,0) is the upper half of word 0.
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16, 0, 1, 8, 0), 1u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16, 0, 1, 1, 0), 2u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16, 0, 1, 0, 8), 128u); // block 1 is below block 0
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16, 0, 1, 0, 16), 4u * 128u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16S, 0, 1, 0, 16), 8u * 128u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16S, 0, 1, 0, 32), 4u * 128u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct16, 0, 1, 0, 32), 16u * 128u);
    // PSMT8 / PSMT4 rows 2 and 3 of a column interleave with rows 0 and 1.
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::T8, 0, 2, 4, 2), 1u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::T8, 0, 2, 0, 4), 96u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::T4, 0, 2, 0, 2), 65u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::T4, 0, 2, 31, 15), 511u);
    // Z formats: in-page block number XOR 0x18.
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Z32, 0, 1, 0, 0), 0x18u * 64u);
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Z16, 0, 1, 0, 0), 0x18u * 128u);
    // Block numbers wrap at 4 MB.
    CHECK_EQ(GsLocalMemory::pixelAddress(Psm::Ct32, 16383, 1, 8, 0), 0u);
}

TEST_CASE("gs memory: every layout maps one page onto one 8 KB page without collisions")
{
    struct Case {
        Psm psm;
        std::uint32_t w, h, bw, unitsPerPage;
    };
    const Case cases[] = {
        {Psm::Ct32, 64, 32, 1, 2048},  {Psm::Ct16, 64, 64, 1, 4096}, {Psm::Ct16S, 64, 64, 1, 4096},
        {Psm::T8, 128, 64, 2, 8192},   {Psm::T4, 128, 128, 2, 16384}, {Psm::Z32, 64, 32, 1, 2048},
        {Psm::Z16, 64, 64, 1, 4096},   {Psm::Z16S, 64, 64, 1, 4096},
    };
    for (const auto& c : cases) {
        std::set<std::uint32_t> seen;
        for (std::uint32_t y = 0; y < c.h; ++y)
            for (std::uint32_t x = 0; x < c.w; ++x) {
                const auto a = GsLocalMemory::pixelAddress(c.psm, 0, c.bw, x, y);
                CHECK(a < c.unitsPerPage);
                seen.insert(a);
            }
        CHECK_EQ(seen.size(), static_cast<std::size_t>(c.unitsPerPage));
    }
}

TEST_CASE("gs memory: modes sharing a 32-bit word keep each other's bits")
{
    GsLocalMemory m;
    m.writePixel(Psm::Ct32, 0, 1, 5, 3, 0x11223344u);
    CHECK_EQ(m.readPixel(Psm::Ct32, 0, 1, 5, 3), 0x11223344u);
    CHECK_EQ(m.readPixel(Psm::Ct24, 0, 1, 5, 3), 0x223344u);
    CHECK_EQ(m.readPixel(Psm::T8H, 0, 1, 5, 3), 0x11u);
    CHECK_EQ(m.readPixel(Psm::T4HL, 0, 1, 5, 3), 0x1u);
    CHECK_EQ(m.readPixel(Psm::T4HH, 0, 1, 5, 3), 0x1u);
    m.writePixel(Psm::Ct24, 0, 1, 5, 3, 0xFFAABBCCu); // alpha byte kept
    CHECK_EQ(m.readPixel(Psm::Ct32, 0, 1, 5, 3), 0x11AABBCCu);
    m.writePixel(Psm::T4HH, 0, 1, 5, 3, 0x7u);
    m.writePixel(Psm::T4HL, 0, 1, 5, 3, 0x9u);
    CHECK_EQ(m.readPixel(Psm::Ct32, 0, 1, 5, 3), 0x79AABBCCu);
    m.writePixel(Psm::T8H, 0, 1, 5, 3, 0x5Au);
    CHECK_EQ(m.readPixel(Psm::Ct32, 0, 1, 5, 3), 0x5AAABBCCu);

    // 16-, 8- and 4-bit pixels only touch their own bits of the word.
    m.writePixel(Psm::Ct16, 0, 1, 0, 0, 0xBEEFu);
    m.writePixel(Psm::Ct16, 0, 1, 8, 0, 0xCAFEu);
    CHECK_EQ(m.word(0), 0xCAFEBEEFu);
    m.writePixel(Psm::T4, 64, 2, 0, 0, 0xAu);
    m.writePixel(Psm::T4, 64, 2, 0, 2, 0x5u); // nibble 65: the high nibble of byte 32
    CHECK_EQ(m.readPixel(Psm::T4, 64, 2, 0, 0), 0xAu);
    CHECK_EQ(m.word(64u * 64u + 8u) >> 4 & 0xFu, 0x5u);
}

TEST_CASE("gs memory: PSM field values")
{
    CHECK(graphics::psmFromField(0x00) == Psm::Ct32);
    CHECK(graphics::psmFromField(0x3A) == Psm::Z16S);
    CHECK(!graphics::psmFromField(0x03).has_value());
    CHECK_EQ(graphics::transferBits(Psm::Ct24), 24u);
    CHECK_EQ(graphics::transferBits(Psm::T4HH), 4u);
}

#include "p3fes/graphics/gs_image.hpp"

TEST_CASE("gs image: RGBA readout of CT32/CT16 and a BMP header")
{
    GsLocalMemory m;
    m.writePixel(Psm::Ct32, 0, 1, 1, 0, 0x80112233u);
    m.writePixel(Psm::Ct16, 64, 1, 0, 1, 0x801Fu); // red 31, alpha bit
    const auto a = graphics::readRgba(m, Psm::Ct32, 0, 1, 0, 0, 2, 1);
    CHECK_EQ(a.rgba[4], 0x33u);
    CHECK_EQ(a.rgba[6], 0x11u);
    CHECK_EQ(a.rgba[7], 0x80u);
    const auto b = graphics::readRgba(m, Psm::Ct16, 64, 1, 0, 0, 1, 2);
    CHECK_EQ(b.rgba[4], 0xF8u);
    CHECK_EQ(b.rgba[7], 0x80u);
    const auto bmp = graphics::encodeBmp(a);
    CHECK_EQ(bmp.size(), 54u + 8u); // 2 px * 3 bytes padded to 8
    CHECK_EQ(bmp[0], 'B');
    CHECK_EQ(bmp[54 + 3], 0x11u); // second pixel in BGR order: blue 0x11 first
    CHECK_EQ(bmp[54 + 5], 0x33u);
}

TEST_CASE("gs image: PCRTC merge blends circuit 1 over circuit 2 with ALP, offset by DBY")
{
    GsLocalMemory m;
    // One CT32 buffer at FBP 0, FBW 1: row 0 white, row 1 black.
    for (std::uint32_t x = 0; x < 4; ++x) {
        m.writePixel(Psm::Ct32, 0, 1, x, 0, 0x80FFFFFFu);
        m.writePixel(Psm::Ct32, 0, 1, x, 1, 0x80000000u);
    }
    std::uint64_t regs[15] = {};
    regs[0] = 3 | (1u << 2) | (1u << 5) | (0x80u << 8); // EN1 EN2 CRTMD 1 MMOD ALP 0x80
    const std::uint64_t disp = (3ull << 23) | (15ull << 32) | (1ull << 44); // MAGH x4, DW 16 -> 4 px, DH 2 lines
    regs[7] = 1u << 9;                       // FBW 1
    regs[8] = disp;
    regs[9] = (1u << 9) | (1ull << 43);      // DBY 1
    regs[10] = disp;
    const auto img = graphics::composeDisplay(m, regs);
    CHECK_EQ(img.width, 4u);
    CHECK_EQ(img.height, 2u);
    // Row 0: white (circuit 1) over black (circuit 2 row 1) at 128/255.
    CHECK_EQ(img.rgba[0], 128u);
    // Circuit 1 alone with SLBG and BGCOLOR red.
    regs[0] = 1 | (1u << 7) | (1u << 5) | (0xFFu << 8);
    regs[14] = 0xFF;
    const auto one = graphics::composeDisplay(m, regs);
    CHECK_EQ(one.rgba[4 * 4 + 0], 0u); // row 1 black, alpha 1
    CHECK_EQ(one.rgba[0], 255u);
}
