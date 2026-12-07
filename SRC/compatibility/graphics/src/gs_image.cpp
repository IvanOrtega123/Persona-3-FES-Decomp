#include "p3fes/graphics/gs_image.hpp"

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
