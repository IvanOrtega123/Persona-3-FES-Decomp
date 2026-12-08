#include "support/test_framework.hpp"

#include "p3fes/graphics/gs_memory.hpp"

#include <algorithm>
#include <iterator>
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

TEST_CASE("gs image: RGBA readout matches readPixel for every mode, base, width and wrap")
{
    GsLocalMemory m;
    std::uint32_t seed = 0x12345678u;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (std::uint32_t i = 0; i < graphics::kGsMemoryBytes / 4u; ++i) m.setWord(i, next());
    const Psm modes[] = {Psm::Ct32, Psm::Ct24, Psm::Ct16, Psm::Ct16S, Psm::T8,  Psm::T4,  Psm::T8H,
                         Psm::T4HL, Psm::T4HH, Psm::Z32,  Psm::Z24,   Psm::Z16, Psm::Z16S};
    const unsigned bitsOf[] = {32, 24, 16, 16, 8, 4, 8, 4, 4, 32, 24, 16, 16};
    unsigned bad = 0;
    for (unsigned k = 0; k < std::size(modes); ++k) {
        for (unsigned trial = 0; trial < 6; ++trial) {
            const std::uint32_t bp = trial == 0 ? 16380u : next() & 16383u; // trial 0 wraps the block number
            const std::uint32_t bw = 1u + (next() % 16u);
            const std::uint32_t x = trial == 1 ? 2040u : next() % 300u; // trial 1 wraps x at 2048
            const std::uint32_t y = trial == 2 ? 2030u : next() % 300u;
            const std::uint32_t w = 1u + next() % 140u, h = 1u + next() % 70u;
            const auto img = graphics::readRgba(m, modes[k], bp, bw, x, y, w, h);
            for (std::uint32_t j = 0; j < h; ++j)
                for (std::uint32_t i = 0; i < w; ++i) {
                    const std::uint32_t p = m.readPixel(modes[k], bp, bw, x + i, y + j);
                    const std::uint8_t* o = &img.rgba[(std::size_t{j} * w + i) * 4u];
                    std::uint8_t e[4];
                    const unsigned bits = bitsOf[k];
                    if (bits >= 24) {
                        e[0] = static_cast<std::uint8_t>(p); e[1] = static_cast<std::uint8_t>(p >> 8);
                        e[2] = static_cast<std::uint8_t>(p >> 16);
                        e[3] = bits == 32 ? static_cast<std::uint8_t>(p >> 24) : 0x80;
                    } else if (bits == 16) {
                        e[0] = static_cast<std::uint8_t>((p & 0x1Fu) << 3);
                        e[1] = static_cast<std::uint8_t>(((p >> 5) & 0x1Fu) << 3);
                        e[2] = static_cast<std::uint8_t>(((p >> 10) & 0x1Fu) << 3);
                        e[3] = (p & 0x8000u) ? 0x80 : 0;
                    } else {
                        e[0] = e[1] = e[2] = static_cast<std::uint8_t>(bits == 8 ? p : p * 17u);
                        e[3] = 0x80;
                    }
                    for (int c = 0; c < 4; ++c) bad += o[c] != e[c];
                }
        }
    }
    CHECK_EQ(bad, 0u);
}

namespace {
// composeDisplay as first written (per-pixel double blend), the reference for the faster one.
graphics::RgbaImage referenceCompose(const GsLocalMemory& mem, const std::uint64_t (&regs)[15])
{
    auto field = [](std::uint64_t v, unsigned lo, unsigned n) {
        return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << n) - 1u));
    };
    const std::uint64_t pmode = regs[0];
    const bool en[2] = {field(pmode, 0, 1) != 0, field(pmode, 1, 1) != 0};
    struct Circuit { bool on = false; graphics::RgbaImage img; std::int32_t ox = 0, oy = 0; } c[2];
    std::int32_t magh = 1, magv = 1, dx0 = 0, dy0 = 0;
    std::uint32_t outW = 0, outH = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!en[i]) continue;
        const std::uint64_t fb = regs[7 + i * 2], disp = regs[8 + i * 2];
        const auto psm = graphics::psmFromField(field(fb, 15, 5));
        if (!psm) continue;
        const std::int32_t mh = static_cast<std::int32_t>(field(disp, 23, 4)) + 1;
        const std::int32_t mv = static_cast<std::int32_t>(field(disp, 27, 2)) + 1;
        const std::uint32_t w = (field(disp, 32, 12) + 1u) / static_cast<std::uint32_t>(mh);
        const std::uint32_t h = (field(disp, 44, 11) + 1u) / static_cast<std::uint32_t>(mv);
        if (w == 0 || h == 0 || w > 2048 || h > 2048) continue;
        if (outW == 0) {
            magh = mh; magv = mv;
            dx0 = static_cast<std::int32_t>(field(disp, 0, 12));
            dy0 = static_cast<std::int32_t>(field(disp, 12, 11));
            outW = w; outH = h;
        }
        c[i].on = true;
        c[i].ox = (static_cast<std::int32_t>(field(disp, 0, 12)) - dx0) / magh;
        c[i].oy = (static_cast<std::int32_t>(field(disp, 12, 11)) - dy0) / magv;
        c[i].img.width = w;
        c[i].img.height = h;
        c[i].img.rgba.resize(std::size_t{w} * h * 4u);
        const unsigned bits = graphics::transferBits(*psm);
        for (std::uint32_t j = 0; j < h; ++j)
            for (std::uint32_t k = 0; k < w; ++k) {
                const std::uint32_t p = mem.readPixel(*psm, field(fb, 0, 9) * 32u, field(fb, 9, 6), field(fb, 32, 11) + k,
                                                      field(fb, 43, 11) + j);
                std::uint8_t* o = &c[i].img.rgba[(std::size_t{j} * w + k) * 4u];
                if (bits >= 24) {
                    o[0] = static_cast<std::uint8_t>(p); o[1] = static_cast<std::uint8_t>(p >> 8);
                    o[2] = static_cast<std::uint8_t>(p >> 16); o[3] = bits == 32 ? static_cast<std::uint8_t>(p >> 24) : 0x80;
                } else {
                    o[0] = static_cast<std::uint8_t>((p & 0x1Fu) << 3); o[1] = static_cast<std::uint8_t>(((p >> 5) & 0x1Fu) << 3);
                    o[2] = static_cast<std::uint8_t>(((p >> 10) & 0x1Fu) << 3); o[3] = (p & 0x8000u) ? 0x80 : 0;
                }
            }
    }
    graphics::RgbaImage out;
    out.width = outW;
    out.height = outH;
    out.rgba.assign(std::size_t{outW} * outH * 4u, 0);
    const std::uint64_t bg = regs[14];
    const bool slbg = field(pmode, 7, 1) != 0, mmod = field(pmode, 5, 1) != 0;
    const std::uint32_t alp = field(pmode, 8, 8);
    auto at = [](const Circuit& k, std::int32_t x, std::int32_t y) -> const std::uint8_t* {
        const std::int32_t lx = x - k.ox, ly = y - k.oy;
        if (!k.on || lx < 0 || ly < 0 || lx >= static_cast<std::int32_t>(k.img.width) || ly >= static_cast<std::int32_t>(k.img.height))
            return nullptr;
        return &k.img.rgba[(static_cast<std::size_t>(ly) * k.img.width + static_cast<std::size_t>(lx)) * 4u];
    };
    for (std::uint32_t y = 0; y < outH; ++y)
        for (std::uint32_t x = 0; x < outW; ++x) {
            const auto xi = static_cast<std::int32_t>(x), yi = static_cast<std::int32_t>(y);
            double back[3] = {static_cast<double>(field(bg, 0, 8)), static_cast<double>(field(bg, 8, 8)),
                              static_cast<double>(field(bg, 16, 8))};
            if (!slbg)
                if (const std::uint8_t* p2 = at(c[1], xi, yi))
                    for (int k = 0; k < 3; ++k) back[k] = p2[k];
            double res[3] = {back[0], back[1], back[2]};
            if (const std::uint8_t* p1 = at(c[0], xi, yi)) {
                const double a = mmod ? alp / 255.0 : std::min(1.0, p1[3] / 128.0);
                for (int k = 0; k < 3; ++k) res[k] = p1[k] * a + back[k] * (1.0 - a);
            }
            std::uint8_t* o = &out.rgba[(std::size_t{y} * outW + x) * 4u];
            for (int k = 0; k < 3; ++k) o[k] = static_cast<std::uint8_t>(std::clamp(res[k] + 0.5, 0.0, 255.0));
            o[3] = 0xFF;
        }
    return out;
}
} // namespace

TEST_CASE("gs image: PCRTC merge equals the per-pixel reference, and reads only displayBlocks")
{
    GsLocalMemory m;
    std::uint32_t seed = 0xC0FFEE01u;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (std::uint32_t i = 0; i < graphics::kGsMemoryBytes / 4u; ++i) {
        std::uint32_t v = next() | (next() << 24);
        // Alpha bytes biased to the exact cases (0, 128+, 255) as well as blends.
        const std::uint32_t pick = next() % 4u;
        if (pick == 0) v &= 0x00FFFFFFu;
        else if (pick == 1) v |= 0x80000000u;
        m.setWord(i, v);
    }
    const std::uint32_t psms[] = {0x00, 0x01, 0x02, 0x0A, 0x30, 0x31, 0x32, 0x3A};
    unsigned bad = 0, partialBad = 0;
    for (unsigned t = 0; t < 60; ++t) {
        std::uint64_t regs[15] = {};
        const std::uint32_t alps[] = {0u, 255u, 128u, next() & 0xFFu};
        regs[0] = (next() & 3u) | ((next() & 1u) << 5) | ((next() & 1u) << 7) | (std::uint64_t{alps[t % 4]} << 8);
        if ((regs[0] & 3u) == 0) regs[0] |= 1u;
        for (unsigned i = 0; i < 2; ++i) {
            const std::uint64_t fbp = next() % 512u, fbw = 1u + next() % 12u, psm = psms[next() % std::size(psms)];
            const std::uint64_t dbx = (t % 7 == 0) ? 2000u : next() % 200u, dby = next() % 300u;
            regs[7 + i * 2] = fbp | (fbw << 9) | (psm << 15) | (dbx << 32) | (dby << 43);
            const std::uint64_t magh = next() % 4u, dw = 63u + next() % 400u, dh = 15u + next() % 200u;
            regs[8 + i * 2] = (next() % 64u) | (std::uint64_t{next() % 32u} << 12) | (magh << 23) | (dw << 32) | (dh << 44);
        }
        regs[14] = next() & 0xFFFFFFu;
        const auto want = referenceCompose(m, regs);
        const auto got = graphics::composeDisplay(m, regs);
        bad += want.width != got.width || want.height != got.height || want.rgba != got.rgba;
        // Only the reported blocks copied into an otherwise different memory give the same picture.
        GsLocalMemory partial;
        for (std::uint32_t i = 0; i < graphics::kGsMemoryBytes / 4u; ++i) partial.setWord(i, ~m.word(i));
        for (const auto& r : graphics::displayBlocks(regs))
            for (std::uint32_t b = 0; b < r.count; ++b)
                for (std::uint32_t w = 0; w < 64; ++w) {
                    const std::uint32_t at = ((r.first + b) % graphics::kGsBlocks) * 64u + w;
                    partial.setWord(at, m.word(at));
                }
        partialBad += graphics::composeDisplay(partial, regs).rgba != got.rgba;
    }
    CHECK_EQ(bad, 0u);
    CHECK_EQ(partialBad, 0u);
}
