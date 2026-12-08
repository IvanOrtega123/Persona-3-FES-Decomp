#include "p3fes/graphics/gs_memory.hpp"

namespace p3fes::graphics {
namespace {

// In-page block order. Each is a bit interleave of the block's column (bx) and row (by) inside the
// page (GS User's Manual figures; equal to PCSX2's blockTable32/16/16S/8/4).
constexpr std::uint32_t block32(std::uint32_t bx, std::uint32_t by) // 8 x 4 blocks (CT32, T8)
{
    return (bx & 1u) | ((by & 1u) << 1) | (((bx >> 1) & 1u) << 2) | (((by >> 1) & 1u) << 3) | ((bx >> 2) << 4);
}
constexpr std::uint32_t block16(std::uint32_t bx, std::uint32_t by) // 4 x 8 blocks (CT16, T4)
{
    return (by & 1u) | ((bx & 1u) << 1) | (((by >> 1) & 1u) << 2) | (((bx >> 1) & 1u) << 3) | ((by >> 2) << 4);
}
constexpr std::uint32_t block16S(std::uint32_t bx, std::uint32_t by) // 4 x 8 blocks (CT16S)
{
    return (by & 1u) | ((bx & 1u) << 1) | (((by >> 2) & 1u) << 2) | (((by >> 1) & 1u) << 3) | (((bx >> 1) & 1u) << 4);
}

// In-block pixel order: 4 columns of 64 bytes stacked vertically.
constexpr std::uint32_t column32(std::uint32_t x, std::uint32_t y) // 8 x 8 words
{
    return (y >> 1) * 16u + (x >> 1) * 4u + (y & 1u) * 2u + (x & 1u);
}
constexpr std::uint32_t column16(std::uint32_t x, std::uint32_t y) // 16 x 8 halfwords
{
    return (y >> 1) * 32u + ((x >> 1) & 3u) * 8u + (y & 1u) * 4u + (x & 1u) * 2u + (x >> 3);
}
constexpr std::uint32_t column8(std::uint32_t x, std::uint32_t y) // 16 x 16 bytes
{
    const std::uint32_t c = y >> 2, r = y & 3u;
    const std::uint32_t k = (x & 7u) ^ ((r >> 1) * 4u) ^ ((c & 1u) * 4u);
    return c * 64u + (k & 1u) * 4u + (k >> 1) * 16u + (x >> 3) * 2u + (r & 1u) * 8u + (r >> 1);
}
constexpr std::uint32_t column4(std::uint32_t x, std::uint32_t y) // 32 x 16 nibbles
{
    const std::uint32_t c = y >> 2, r = y & 3u;
    const std::uint32_t k = (x & 7u) ^ ((r >> 1) * 4u) ^ ((c & 1u) * 4u);
    return c * 128u + (k & 1u) * 8u + (k >> 1) * 32u + (x >> 3) * 2u + (r & 1u) * 16u + (r >> 1);
}

enum class Layout { L32, L16, L16S, L8, L4 };

struct LayoutInfo {
    std::uint32_t pageShiftX, pageShiftY; // log2 page size in pixels
    std::uint32_t blockShiftX, blockShiftY;
    std::uint32_t unitsPerBlock; // address units in a 256-byte block
};

constexpr LayoutInfo info(Layout l)
{
    switch (l) {
    case Layout::L32: return {6, 5, 3, 3, 64};
    case Layout::L16:
    case Layout::L16S: return {6, 6, 4, 3, 128};
    case Layout::L8: return {7, 6, 4, 4, 256};
    case Layout::L4: return {7, 7, 5, 4, 512};
    }
    return {6, 5, 3, 3, 64};
}

Layout layoutOf(Psm psm, std::uint32_t& blockXor)
{
    blockXor = 0;
    switch (psm) {
    case Psm::Z32:
    case Psm::Z24: blockXor = 0x18; return Layout::L32;
    case Psm::Z16: blockXor = 0x18; return Layout::L16;
    case Psm::Z16S: blockXor = 0x18; return Layout::L16S;
    case Psm::Ct16: return Layout::L16;
    case Psm::Ct16S: return Layout::L16S;
    case Psm::T8: return Layout::L8;
    case Psm::T4: return Layout::L4;
    default: return Layout::L32; // CT32, CT24, T8H, T4HL, T4HH
    }
}

} // namespace

std::optional<Psm> psmFromField(std::uint32_t f) noexcept
{
    switch (f) {
    case 0x00: case 0x01: case 0x02: case 0x0A: case 0x13: case 0x14: case 0x1B: case 0x24: case 0x2C:
    case 0x30: case 0x31: case 0x32: case 0x3A:
        return static_cast<Psm>(f);
    default: return std::nullopt;
    }
}

unsigned transferBits(Psm psm) noexcept
{
    switch (psm) {
    case Psm::Ct32: case Psm::Z32: return 32;
    case Psm::Ct24: case Psm::Z24: return 24;
    case Psm::Ct16: case Psm::Ct16S: case Psm::Z16: case Psm::Z16S: return 16;
    case Psm::T8: case Psm::T8H: return 8;
    case Psm::T4: case Psm::T4HL: case Psm::T4HH: return 4;
    }
    return 32;
}

const char* psmName(Psm psm) noexcept
{
    switch (psm) {
    case Psm::Ct32: return "PSMCT32";
    case Psm::Ct24: return "PSMCT24";
    case Psm::Ct16: return "PSMCT16";
    case Psm::Ct16S: return "PSMCT16S";
    case Psm::T8: return "PSMT8";
    case Psm::T4: return "PSMT4";
    case Psm::T8H: return "PSMT8H";
    case Psm::T4HL: return "PSMT4HL";
    case Psm::T4HH: return "PSMT4HH";
    case Psm::Z32: return "PSMZ32";
    case Psm::Z24: return "PSMZ24";
    case Psm::Z16: return "PSMZ16";
    case Psm::Z16S: return "PSMZ16S";
    }
    return "?";
}

std::uint32_t GsLocalMemory::pixelAddress(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
                                          std::uint32_t y) noexcept
{
    x &= 2047u;
    y &= 2047u;
    std::uint32_t blockXor = 0;
    const Layout l = layoutOf(psm, blockXor);
    const LayoutInfo li = info(l);
    const std::uint32_t pagesPerRow = (bw << 6) >> li.pageShiftX;
    const std::uint32_t page = (y >> li.pageShiftY) * pagesPerRow + (x >> li.pageShiftX);
    const std::uint32_t pxInPageX = x & ((1u << li.pageShiftX) - 1u);
    const std::uint32_t pxInPageY = y & ((1u << li.pageShiftY) - 1u);
    const std::uint32_t bx = pxInPageX >> li.blockShiftX, by = pxInPageY >> li.blockShiftY;
    const std::uint32_t cx = x & ((1u << li.blockShiftX) - 1u), cy = y & ((1u << li.blockShiftY) - 1u);
    std::uint32_t blk = 0, col = 0;
    switch (l) {
    case Layout::L32: blk = block32(bx, by); col = column32(cx, cy); break;
    case Layout::L16: blk = block16(bx, by); col = column16(cx, cy); break;
    case Layout::L16S: blk = block16S(bx, by); col = column16(cx, cy); break;
    case Layout::L8: blk = block32(bx, by); col = column8(cx, cy); break;
    case Layout::L4: blk = block16(bx, by); col = column4(cx, cy); break;
    }
    const std::uint32_t block = (bp + page * 32u + (blk ^ blockXor)) & (kGsBlocks - 1u);
    return block * li.unitsPerBlock + col;
}

GsLocalMemory::PageGeometry GsLocalMemory::pageGeometry(Psm psm) noexcept
{
    std::uint32_t blockXor = 0;
    const LayoutInfo li = info(layoutOf(psm, blockXor));
    return {li.pageShiftX, li.pageShiftY, li.unitsPerBlock};
}

std::uint32_t GsLocalMemory::readPixel(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
                                       std::uint32_t y) const noexcept
{
    return readAt(psm, pixelAddress(psm, bp, bw, x, y));
}

std::uint32_t GsLocalMemory::readAt(Psm psm, std::uint32_t a) const noexcept
{
    switch (psm) {
    case Psm::Ct32: case Psm::Z32: return word(a);
    case Psm::Ct24: case Psm::Z24: return word(a) & 0x00FFFFFFu;
    case Psm::Ct16: case Psm::Ct16S: case Psm::Z16: case Psm::Z16S: return (word(a >> 1) >> ((a & 1u) * 16u)) & 0xFFFFu;
    case Psm::T8: return (word(a >> 2) >> ((a & 3u) * 8u)) & 0xFFu;
    case Psm::T4: return (word(a >> 3) >> ((a & 7u) * 4u)) & 0xFu;
    case Psm::T8H: return word(a) >> 24;
    case Psm::T4HL: return (word(a) >> 24) & 0xFu;
    case Psm::T4HH: return word(a) >> 28;
    }
    return 0;
}

void GsLocalMemory::writePixel(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y,
                               std::uint32_t v) noexcept
{
    const std::uint32_t a = pixelAddress(psm, bp, bw, x, y);
    auto merge = [this](std::uint32_t index, std::uint32_t mask, std::uint32_t bits) {
        setWord(index, (word(index) & ~mask) | (bits & mask));
    };
    switch (psm) {
    case Psm::Ct32: case Psm::Z32: setWord(a, v); break;
    case Psm::Ct24: case Psm::Z24: merge(a, 0x00FFFFFFu, v); break;
    case Psm::Ct16: case Psm::Ct16S: case Psm::Z16: case Psm::Z16S: {
        const std::uint32_t s = (a & 1u) * 16u;
        merge(a >> 1, 0xFFFFu << s, v << s);
        break;
    }
    case Psm::T8: {
        const std::uint32_t s = (a & 3u) * 8u;
        merge(a >> 2, 0xFFu << s, v << s);
        break;
    }
    case Psm::T4: {
        const std::uint32_t s = (a & 7u) * 4u;
        merge(a >> 3, 0xFu << s, v << s);
        break;
    }
    case Psm::T8H: merge(a, 0xFF000000u, v << 24); break;
    case Psm::T4HL: merge(a, 0x0F000000u, v << 24); break;
    case Psm::T4HH: merge(a, 0xF0000000u, v << 28); break;
    }
}

} // namespace p3fes::graphics
