// GS local memory: 4 MB of swizzled pixel storage (docs/graphics-compatibility.md).
//
// Fact (GS User's Manual ch. 8, ps2tek "GS Local Memory"): the memory is organised as 512 pages of
// 8 KB, each page 32 blocks of 256 bytes, each block 4 columns of 64 bytes. A buffer is named by a
// block pointer (BP, in 256-byte blocks) and a width (BW, in 64-pixel units). Each pixel storage
// mode (PSM) has its own page size and its own order of blocks inside a page and of pixels inside
// a block. The orders are generated here from their bit structure; they were checked entry by
// entry against the swizzle tables of PCSX2 (GSTables.cpp, a GPL reference not copied here).
//
// Implementation decisions (stated): x and y wrap at 2048 (the GS's 11-bit coordinate range);
// block numbers wrap at 16384 (4 MB). Z formats use the colour layout with the block number's
// in-page bits XORed with 0x18 (as PCSX2 does; the manual draws the same arrangement).
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace p3fes::graphics {

enum class Psm : std::uint8_t {
    Ct32 = 0x00,
    Ct24 = 0x01,
    Ct16 = 0x02,
    Ct16S = 0x0A,
    T8 = 0x13,
    T4 = 0x14,
    T8H = 0x1B,
    T4HL = 0x24,
    T4HH = 0x2C,
    Z32 = 0x30,
    Z24 = 0x31,
    Z16 = 0x32,
    Z16S = 0x3A,
};

// The PSM for a 6-bit register field, or nothing when the value names no storage mode.
[[nodiscard]] std::optional<Psm> psmFromField(std::uint32_t field) noexcept;
// Bits a pixel of this mode occupies in a host transfer (32, 24, 16, 8 or 4).
[[nodiscard]] unsigned transferBits(Psm psm) noexcept;
[[nodiscard]] const char* psmName(Psm psm) noexcept;

inline constexpr std::uint32_t kGsMemoryBytes = 4u * 1024u * 1024u;
inline constexpr std::uint32_t kGsBlocks = kGsMemoryBytes / 256u;

class GsLocalMemory {
public:
    GsLocalMemory() : words_(kGsMemoryBytes / 4u, 0u) {}

    // Address of pixel (x, y) in the units of its layout: 32-bit word index for the 32/24-bit
    // layouts (and the 8H/4HL/4HH modes, which live in a PSMCT32 word), halfword index for 16-bit,
    // byte index for 8-bit, nibble index for 4-bit.
    [[nodiscard]] static std::uint32_t pixelAddress(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
                                                    std::uint32_t y) noexcept;

    // Pixel value in the bits the mode stores (e.g. 24 bits for CT24, 4 bits for T4HH).
    [[nodiscard]] std::uint32_t readPixel(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x,
                                          std::uint32_t y) const noexcept;
    // The value readPixel returns for an address pixelAddress gave.
    [[nodiscard]] std::uint32_t readAt(Psm psm, std::uint32_t address) const noexcept;

    // Page geometry of a mode, for callers that walk many pixels: a page is 1 << shiftX by
    // 1 << shiftY pixels, and pixelAddress(psm, bp, bw, x, y) equals
    // ((bp + page * 32 + inPage / unitsPerBlock) mod 16384) * unitsPerBlock + inPage % unitsPerBlock,
    // where page = (y >> shiftY) * ((bw << 6) >> shiftX) + (x >> shiftX) (x, y wrapped at 2048) and
    // inPage = pixelAddress(psm, 0, 1, x mod page width, y mod page height).
    struct PageGeometry {
        std::uint32_t shiftX, shiftY, unitsPerBlock;
    };
    [[nodiscard]] static PageGeometry pageGeometry(Psm psm) noexcept;
    // Writes only the bits the mode stores; the rest of the word is kept (CT24 keeps bits 31:24,
    // T8H keeps 23:0, ...).
    void writePixel(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y,
                    std::uint32_t value) noexcept;

    [[nodiscard]] std::uint32_t word(std::uint32_t index) const noexcept { return words_[index & (words_.size() - 1)]; }
    void setWord(std::uint32_t index, std::uint32_t v) noexcept { words_[index & (words_.size() - 1)] = v; }
    [[nodiscard]] const std::vector<std::uint32_t>& words() const noexcept { return words_; }
    // All 4 MB at once (kGsMemoryBytes / 4 words), for a backend's readback.
    [[nodiscard]] std::uint32_t* wordData() noexcept { return words_.data(); }

private:
    std::vector<std::uint32_t> words_;
};

} // namespace p3fes::graphics
