// GIF packet processing: GIFtags and their data turned into GS register writes
// (docs/graphics-compatibility.md).
//
// Fact (EE User's Manual ch. 7 "GIF", ps2tek "GIF"): a GIF packet is a sequence of GIFtag + data
// blocks, ending with a tag whose EOP = 1. GIFtag (128 bits): NLOOP 14:0, EOP 15, PRE 46,
// PRIM 57:47, FLG 59:58 (0 PACKED, 1 REGLIST, 2 IMAGE, 3 disabled = IMAGE), NREG 63:60 (0 = 16),
// REGS 127:64 (4-bit register descriptors). PACKED: one quadword per descriptor, converted per
// descriptor (RGBAQ, ST, UV, XYZF2, XYZ2, FOG, A+D, ...). REGLIST: one 64-bit word per descriptor,
// written as is; an odd total leaves the last 64 bits of the last quadword unused. IMAGE: NLOOP
// quadwords, each two 64-bit writes to HWREG. Q is reset to 1.0 when a tag is read; a PACKED ST
// sets it and a PACKED RGBAQ uses it. PRE writes the PRIM field to PRIM (PACKED tags only, as in
// PCSX2; the manual's wording does not settle REGLIST/IMAGE).
//
// One GifUnpacker keeps the tag state of one PATH, so a packet may arrive split across several
// consume() calls (e.g. one DMA slice at a time). PATH arbitration is not here yet.
#pragma once

#include "p3fes/graphics/gs_core.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>
#include <span>

namespace p3fes::graphics {

struct GifTag {
    std::uint32_t nloop = 0;
    bool eop = false;
    bool pre = false;
    std::uint16_t prim = 0;
    std::uint8_t flg = 0;
    std::uint8_t nreg = 16;
    std::uint64_t regs = 0;

    [[nodiscard]] static GifTag decode(runtime::U128 q) noexcept;
};

namespace gifdesc {
inline constexpr std::uint8_t Prim = 0x0, Rgbaq = 0x1, St = 0x2, Uv = 0x3, Xyzf2 = 0x4, Xyz2 = 0x5, Tex0_1 = 0x6,
                              Tex0_2 = 0x7, Clamp_1 = 0x8, Clamp_2 = 0x9, Fog = 0xA, Reserved = 0xB, Xyzf3 = 0xC,
                              Xyz3 = 0xD, AD = 0xE, Nop = 0xF;
}

class GifUnpacker {
public:
    explicit GifUnpacker(GsCore& gs) : gs_(gs) {}

    // Processes every quadword given (tags and data).
    void consume(std::span<const runtime::U128> qwords);
    void consume(runtime::U128 q) { consume(std::span<const runtime::U128>(&q, 1)); }

    // Forgets any tag in progress (GIF_CTRL.RST).
    void reset() noexcept
    {
        inTag_ = false;
        eop_ = false;
        loopsLeft_ = 0;
        regIndex_ = 0;
        q_ = 0x3F800000u;
    }

    // No tag is in progress: the next quadword is read as a GIFtag.
    [[nodiscard]] bool betweenTags() const noexcept { return !inTag_; }
    // The last completed tag had EOP = 1 and no tag is in progress: the packet ended.
    [[nodiscard]] bool packetEnded() const noexcept { return !inTag_ && eop_; }
    [[nodiscard]] std::uint64_t tagsRead() const noexcept { return tags_; }

private:
    void readTag(runtime::U128 q);
    void packed(runtime::U128 q, std::uint8_t desc);
    void advance();

    GsCore& gs_;
    GifTag tag_{};
    bool inTag_ = false;
    bool eop_ = false;
    std::uint32_t loopsLeft_ = 0;
    unsigned regIndex_ = 0;
    std::uint32_t q_ = 0x3F800000u; // 1.0f
    std::uint64_t tags_ = 0;
};

} // namespace p3fes::graphics
