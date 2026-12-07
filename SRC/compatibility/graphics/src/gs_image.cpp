#include "p3fes/graphics/gs_image.hpp"

#include <algorithm>

namespace p3fes::graphics {

RgbaImage readRgba(const GsLocalMemory& mem, Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
                   std::uint32_t y, std::uint32_t w, std::uint32_t h)
{
    RgbaImage img;
    img.width = w;
    img.height = h;
    img.rgba.resize(std::size_t{w} * h * 4u);
    const unsigned bits = transferBits(psm);
    for (std::uint32_t j = 0; j < h; ++j) {
        for (std::uint32_t i = 0; i < w; ++i) {
            const std::uint32_t p = mem.readPixel(psm, bp, bw, x + i, y + j);
            std::uint8_t* o = &img.rgba[(std::size_t{j} * w + i) * 4u];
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
    return img;
}

RgbaImage composeDisplay(const GsLocalMemory& mem, const std::uint64_t (&regs)[15])
{
    auto field = [](std::uint64_t v, unsigned lo, unsigned n) {
        return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << n) - 1u));
    };
    const std::uint64_t pmode = regs[0];
    const bool en[2] = {field(pmode, 0, 1) != 0, field(pmode, 1, 1) != 0};
    struct Circuit {
        bool on = false;
        RgbaImage img;
        std::int32_t ox = 0, oy = 0; // position in the output
    } c[2];
    std::int32_t magh = 1, magv = 1, dx0 = 0, dy0 = 0;
    std::uint32_t outW = 0, outH = 0;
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
        if (outW == 0) {
            magh = mh;
            magv = mv;
            dx0 = static_cast<std::int32_t>(field(disp, 0, 12));
            dy0 = static_cast<std::int32_t>(field(disp, 12, 11));
            outW = w;
            outH = h;
        }
        c[i].on = true;
        c[i].ox = (static_cast<std::int32_t>(field(disp, 0, 12)) - dx0) / magh;
        c[i].oy = (static_cast<std::int32_t>(field(disp, 12, 11)) - dy0) / magv;
        c[i].img = readRgba(mem, *psm, field(fb, 0, 9) * 32u, field(fb, 9, 6), field(fb, 32, 11), field(fb, 43, 11), w, h);
    }
    RgbaImage out;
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
    for (std::uint32_t y = 0; y < outH; ++y) {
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
