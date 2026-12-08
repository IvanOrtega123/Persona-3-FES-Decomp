#include "p3fes/graphics/gs_image.hpp"

#include <algorithm>
#include <bit>

namespace p3fes::graphics {

namespace {

// Writes RGBA for every pixel of the rectangle; `fetch(address)` is readAt for the mode and
// `bits` its transferBits (see the header for the conversions).
template <class Fetch>
void readRows(RgbaImage& img, Psm psm, unsigned bits, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
              std::uint32_t y, Fetch fetch)
{
    // Addresses come from one page's table instead of pixelAddress per pixel (the identity is
    // stated at GsLocalMemory::pageGeometry); the live window reads two buffers every vblank.
    const auto geo = GsLocalMemory::pageGeometry(psm);
    const std::uint32_t pageW = 1u << geo.shiftX, pageH = 1u << geo.shiftY;
    const unsigned unitShift = static_cast<unsigned>(std::countr_zero(geo.unitsPerBlock));
    std::vector<std::uint32_t> inPage(std::size_t{pageW} * pageH);
    for (std::uint32_t py = 0; py < pageH; ++py)
        for (std::uint32_t px = 0; px < pageW; ++px)
            inPage[std::size_t{py} * pageW + px] = GsLocalMemory::pixelAddress(psm, 0, 1, px, py);
    const std::uint32_t pagesPerRow = (bw << 6) >> geo.shiftX;
    for (std::uint32_t j = 0; j < img.height; ++j) {
        const std::uint32_t yy = (y + j) & 2047u;
        const std::uint32_t* row = &inPage[std::size_t{yy & (pageH - 1u)} * pageW];
        const std::uint32_t rowPage = (yy >> geo.shiftY) * pagesPerRow;
        std::uint8_t* o = &img.rgba[std::size_t{j} * img.width * 4u];
        for (std::uint32_t i = 0; i < img.width; ++i, o += 4) {
            const std::uint32_t xx = (x + i) & 2047u;
            const std::uint32_t in = row[xx & (pageW - 1u)];
            const std::uint32_t page = rowPage + (xx >> geo.shiftX);
            const std::uint32_t block = (bp + page * 32u + (in >> unitShift)) & (kGsBlocks - 1u);
            const std::uint32_t p = fetch((block << unitShift) + (in & (geo.unitsPerBlock - 1u)));
            if (bits >= 24) {
                o[0] = static_cast<std::uint8_t>(p);
                o[1] = static_cast<std::uint8_t>(p >> 8);
                o[2] = static_cast<std::uint8_t>(p >> 16);
                o[3] = bits == 32 ? static_cast<std::uint8_t>(p >> 24) : 0x80;
            } else if (bits == 16) {
                o[0] = static_cast<std::uint8_t>((p & 0x1Fu) << 3);
                o[1] = static_cast<std::uint8_t>(((p >> 5) & 0x1Fu) << 3);
                o[2] = static_cast<std::uint8_t>(((p >> 10) & 0x1Fu) << 3);
                o[3] = (p & 0x8000u) ? 0x80 : 0;
            } else {
                const auto g = static_cast<std::uint8_t>(bits == 8 ? p : p * 17u);
                o[0] = o[1] = o[2] = g;
                o[3] = 0x80;
            }
        }
    }
}

} // namespace

RgbaImage readRgba(const GsLocalMemory& mem, Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
                   std::uint32_t y, std::uint32_t w, std::uint32_t h)
{
    RgbaImage img;
    img.width = w;
    img.height = h;
    img.rgba.resize(std::size_t{w} * h * 4u);
    // The colour modes the display shows read the words directly (as readAt does for them).
    const std::uint32_t* words = mem.words().data();
    switch (psm) {
    case Psm::Ct32: case Psm::Z32:
        readRows(img, psm, 32, bp, bw, x, y, [words](std::uint32_t a) { return words[a]; });
        break;
    case Psm::Ct24: case Psm::Z24:
        readRows(img, psm, 24, bp, bw, x, y, [words](std::uint32_t a) { return words[a] & 0x00FFFFFFu; });
        break;
    case Psm::Ct16: case Psm::Ct16S: case Psm::Z16: case Psm::Z16S:
        readRows(img, psm, 16, bp, bw, x, y,
                 [words](std::uint32_t a) { return (words[a >> 1] >> ((a & 1u) * 16u)) & 0xFFFFu; });
        break;
    default:
        readRows(img, psm, transferBits(psm), bp, bw, x, y, [&mem, psm](std::uint32_t a) { return mem.readAt(psm, a); });
        break;
    }
    return img;
}

namespace {

std::uint32_t field(std::uint64_t v, unsigned lo, unsigned n)
{
    return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << n) - 1u));
}

// What each read circuit shows, from the registers (see composeDisplay in gs_image.hpp).
struct CircuitSetup {
    bool on = false;
    Psm psm = Psm::Ct32;
    std::uint32_t bp = 0, bw = 0, x = 0, y = 0, w = 0, h = 0;
    std::int32_t ox = 0, oy = 0; // position in the output
};

struct DisplaySetup {
    CircuitSetup c[2];
    std::uint32_t outW = 0, outH = 0;
};

DisplaySetup displaySetup(const std::uint64_t (&regs)[15])
{
    DisplaySetup d;
    const std::uint64_t pmode = regs[0];
    const bool en[2] = {field(pmode, 0, 1) != 0, field(pmode, 1, 1) != 0};
    std::int32_t magh = 1, magv = 1, dx0 = 0, dy0 = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!en[i]) continue;
        const std::uint64_t fb = regs[7 + i * 2], disp = regs[8 + i * 2];
        const auto psm = psmFromField(field(fb, 15, 5));
        if (!psm) continue;
        const std::int32_t mh = static_cast<std::int32_t>(field(disp, 23, 4)) + 1;
        const std::int32_t mv = static_cast<std::int32_t>(field(disp, 27, 2)) + 1;
        const std::uint32_t w = (field(disp, 32, 12) + 1u) / static_cast<std::uint32_t>(mh);
        const std::uint32_t h = (field(disp, 44, 11) + 1u) / static_cast<std::uint32_t>(mv);
        if (w == 0 || h == 0 || w > 2048 || h > 2048) continue;
        if (d.outW == 0) {
            magh = mh;
            magv = mv;
            dx0 = static_cast<std::int32_t>(field(disp, 0, 12));
            dy0 = static_cast<std::int32_t>(field(disp, 12, 11));
            d.outW = w;
            d.outH = h;
        }
        CircuitSetup& k = d.c[i];
        k.on = true;
        k.psm = *psm;
        k.bp = field(fb, 0, 9) * 32u;
        k.bw = field(fb, 9, 6);
        k.x = field(fb, 32, 11);
        k.y = field(fb, 43, 11);
        k.w = w;
        k.h = h;
        k.ox = (static_cast<std::int32_t>(field(disp, 0, 12)) - dx0) / magh;
        k.oy = (static_cast<std::int32_t>(field(disp, 12, 11)) - dy0) / magv;
    }
    return d;
}

} // namespace

RgbaImage composeDisplay(const GsLocalMemory& mem, const std::uint64_t (&regs)[15])
{
    const DisplaySetup d = displaySetup(regs);
    struct Circuit {
        bool on = false;
        RgbaImage img;
        std::int32_t ox = 0, oy = 0; // position in the output
    } c[2];
    for (unsigned i = 0; i < 2; ++i) {
        const CircuitSetup& k = d.c[i];
        if (!k.on) continue;
        c[i].on = true;
        c[i].ox = k.ox;
        c[i].oy = k.oy;
        c[i].img = readRgba(mem, k.psm, k.bp, k.bw, k.x, k.y, k.w, k.h);
    }
    const std::uint32_t outW = d.outW, outH = d.outH;
    RgbaImage out;
    out.width = outW;
    out.height = outH;
    out.rgba.resize(std::size_t{outW} * outH * 4u);
    const std::uint64_t pmode = regs[0];
    const std::uint64_t bg = regs[14];
    const bool slbg = field(pmode, 7, 1) != 0, mmod = field(pmode, 5, 1) != 0;
    const std::uint32_t alp = field(pmode, 8, 8);
    // Circuit k's pixel row y, with the output columns [x0, x1) it covers (empty when off).
    struct Row {
        const std::uint8_t* px = nullptr; // pixel of output column 0 (may lie outside the row)
        std::int32_t x0 = 0, x1 = 0;
    };
    auto rowOf = [outW](const Circuit& k, std::int32_t y) {
        Row r;
        const std::int32_t ly = y - k.oy;
        if (!k.on || ly < 0 || ly >= static_cast<std::int32_t>(k.img.height)) return r;
        r.x0 = std::max<std::int32_t>(0, k.ox);
        r.x1 = std::min<std::int32_t>(static_cast<std::int32_t>(outW), k.ox + static_cast<std::int32_t>(k.img.width));
        r.px = k.img.rgba.data() + (static_cast<std::ptrdiff_t>(ly) * k.img.width - k.ox) * 4;
        return r;
    };
    // res = p1 * a + back * (1 - a), rounded and clamped, per pixel, with a = ALP / 255 (MMOD 1)
    // or min(1, A / 128); a = 1 (A >= 128) and a = 0 give p1 and back exactly, so those pixels
    // skip the floating-point blend.
    const std::uint8_t bgRgb[3] = {static_cast<std::uint8_t>(field(bg, 0, 8)), static_cast<std::uint8_t>(field(bg, 8, 8)),
                                   static_cast<std::uint8_t>(field(bg, 16, 8))};
    const double fixedAlpha = alp / 255.0;
    for (std::uint32_t y = 0; y < outH; ++y) {
        const Row r1 = rowOf(c[0], static_cast<std::int32_t>(y));
        const Row r2 = slbg ? Row{} : rowOf(c[1], static_cast<std::int32_t>(y));
        std::uint8_t* o = &out.rgba[std::size_t{y} * outW * 4u];
        for (std::int32_t x = 0; x < static_cast<std::int32_t>(outW); ++x, o += 4) {
            const std::uint8_t* back = (x >= r2.x0 && x < r2.x1) ? r2.px + x * 4 : bgRgb;
            const std::uint8_t* p1 = (x >= r1.x0 && x < r1.x1) ? r1.px + x * 4 : nullptr;
            const std::uint8_t* src = back;
            double a = 0.0;
            if (p1) {
                const std::uint32_t level = mmod ? alp : p1[3]; // a = 1 at 255 (MMOD 1) or >= 128
                if (mmod ? level == 255u : level >= 128u) src = p1;
                else if (level != 0) a = mmod ? fixedAlpha : p1[3] / 128.0;
            }
            if (a == 0.0) {
                o[0] = src[0], o[1] = src[1], o[2] = src[2];
            } else {
                for (int k = 0; k < 3; ++k) {
                    const double res = p1[k] * a + static_cast<double>(back[k]) * (1.0 - a);
                    o[k] = static_cast<std::uint8_t>(std::clamp(res + 0.5, 0.0, 255.0));
                }
            }
            o[3] = 0xFF;
        }
    }
    return out;
}

std::array<BlockRange, 2> displayBlocks(const std::uint64_t (&regs)[15])
{
    std::array<BlockRange, 2> out{};
    const DisplaySetup d = displaySetup(regs);
    for (unsigned i = 0; i < 2; ++i) {
        const CircuitSetup& k = d.c[i];
        if (!k.on) continue;
        const auto geo = GsLocalMemory::pageGeometry(k.psm);
        if (k.x + k.w > 2048u || k.y + k.h > 2048u) { // coordinates wrap: read everything
            out[i] = {0, kGsBlocks};
            continue;
        }
        const std::uint32_t pagesPerRow = (k.bw << 6) >> geo.shiftX;
        const std::uint32_t firstPage = (k.y >> geo.shiftY) * pagesPerRow + (k.x >> geo.shiftX);
        const std::uint32_t lastPage = ((k.y + k.h - 1u) >> geo.shiftY) * pagesPerRow + ((k.x + k.w - 1u) >> geo.shiftX);
        const std::uint64_t count = (std::uint64_t{lastPage} - firstPage + 1u) * 32u;
        out[i] = {(k.bp + firstPage * 32u) % kGsBlocks, static_cast<std::uint32_t>(std::min<std::uint64_t>(count, kGsBlocks))};
    }
    return out;
}

std::vector<std::uint8_t> encodeBmp(const RgbaImage& img)
{
    const std::uint32_t stride = (img.width * 3u + 3u) & ~3u;
    const std::uint32_t dataSize = stride * img.height;
    std::vector<std::uint8_t> out(54u + dataSize, 0);
    auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (unsigned b = 0; b < 4; ++b) out[at + b] = static_cast<std::uint8_t>(v >> (b * 8));
    };
    out[0] = 'B';
    out[1] = 'M';
    put32(2, static_cast<std::uint32_t>(out.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, img.width);
    put32(22, img.height); // bottom-up rows
    out[26] = 1;
    out[28] = 24;
    put32(34, dataSize);
    for (std::uint32_t j = 0; j < img.height; ++j) {
        const std::uint8_t* src = &img.rgba[std::size_t{img.height - 1u - j} * img.width * 4u];
        std::uint8_t* dst = &out[54u + std::size_t{j} * stride];
        for (std::uint32_t i = 0; i < img.width; ++i) {
            dst[i * 3 + 0] = src[i * 4 + 2];
            dst[i * 3 + 1] = src[i * 4 + 1];
            dst[i * 3 + 2] = src[i * 4 + 0];
        }
    }
    return out;
}

} // namespace p3fes::graphics
