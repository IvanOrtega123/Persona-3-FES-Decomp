#include "p3fes/graphics/gif.hpp"

namespace p3fes::graphics {
namespace {

std::uint64_t field(std::uint64_t v, unsigned lo, unsigned count)
{
    return (v >> lo) & ((std::uint64_t{1} << count) - 1u);
}

} // namespace

GifTag GifTag::decode(runtime::U128 q) noexcept
{
    GifTag t;
    t.nloop = static_cast<std::uint32_t>(field(q.lo, 0, 15));
    t.eop = field(q.lo, 15, 1) != 0;
    t.pre = field(q.lo, 46, 1) != 0;
    t.prim = static_cast<std::uint16_t>(field(q.lo, 47, 11));
    t.flg = static_cast<std::uint8_t>(field(q.lo, 58, 2));
    const auto nreg = static_cast<std::uint8_t>(field(q.lo, 60, 4));
    t.nreg = nreg == 0 ? 16 : nreg;
    t.regs = q.hi;
    return t;
}

void GifUnpacker::readTag(runtime::U128 q)
{
    tag_ = GifTag::decode(q);
    ++tags_;
    q_ = 0x3F800000u;
    eop_ = tag_.eop;
    if (tag_.pre && tag_.flg == 0) gs_.writeRegister(gsreg::Prim, tag_.prim);
    loopsLeft_ = tag_.nloop;
    regIndex_ = 0;
    inTag_ = loopsLeft_ != 0;
}

void GifUnpacker::advance()
{
    if (++regIndex_ < tag_.nreg) return;
    regIndex_ = 0;
    if (--loopsLeft_ == 0) inTag_ = false;
}

void GifUnpacker::packed(runtime::U128 q, std::uint8_t desc)
{
    switch (desc) {
    case gifdesc::Prim: gs_.writeRegister(gsreg::Prim, field(q.lo, 0, 11)); break;
    case gifdesc::Rgbaq:
        gs_.writeRegister(gsreg::Rgbaq, field(q.lo, 0, 8) | (field(q.lo, 32, 8) << 8) | (field(q.hi, 0, 8) << 16) |
                                            (field(q.hi, 32, 8) << 24) | (std::uint64_t{q_} << 32));
        break;
    case gifdesc::St:
        q_ = static_cast<std::uint32_t>(field(q.hi, 0, 32));
        gs_.writeRegister(gsreg::St, q.lo);
        break;
    case gifdesc::Uv: gs_.writeRegister(gsreg::Uv, field(q.lo, 0, 14) | (field(q.lo, 32, 14) << 16)); break;
    case gifdesc::Xyzf2: {
        const bool adc = field(q.hi, 47, 1) != 0;
        const std::uint64_t v = field(q.lo, 0, 16) | (field(q.lo, 32, 16) << 16) | (field(q.hi, 4, 24) << 32) |
                                (field(q.hi, 36, 8) << 56);
        gs_.writeRegister(adc ? gsreg::Xyzf3 : gsreg::Xyzf2, v);
        break;
    }
    case gifdesc::Xyz2: {
        const bool adc = field(q.hi, 47, 1) != 0;
        const std::uint64_t v = field(q.lo, 0, 16) | (field(q.lo, 32, 16) << 16) | (field(q.hi, 0, 32) << 32);
        gs_.writeRegister(adc ? gsreg::Xyz3 : gsreg::Xyz2, v);
        break;
    }
    case gifdesc::Tex0_1: case gifdesc::Tex0_2: case gifdesc::Clamp_1: case gifdesc::Clamp_2:
    case gifdesc::Xyzf3: case gifdesc::Xyz3:
        gs_.writeRegister(desc, q.lo); // descriptor = register address for these
        break;
    case gifdesc::Fog: gs_.writeRegister(gsreg::Fog, field(q.hi, 36, 8) << 56); break;
    case gifdesc::AD: gs_.writeRegister(static_cast<std::uint8_t>(field(q.hi, 0, 8)), q.lo); break;
    case gifdesc::Reserved: // Unknown: the manual lists 0xB as reserved; nothing is written
    case gifdesc::Nop:
    default: break;
    }
}

void GifUnpacker::consume(std::span<const runtime::U128> qwords)
{
    for (const auto& q : qwords) {
        if (!inTag_) {
            readTag(q);
            continue;
        }
        switch (tag_.flg) {
        case 0: // PACKED
            packed(q, static_cast<std::uint8_t>((tag_.regs >> (regIndex_ * 4u)) & 0xFu));
            advance();
            break;
        case 1: // REGLIST: two registers per quadword
            for (const std::uint64_t half : {q.lo, q.hi}) {
                if (!inTag_) break; // odd count: the upper half is padding
                const auto desc = static_cast<std::uint8_t>((tag_.regs >> (regIndex_ * 4u)) & 0xFu);
                // Descriptors 0x0-0xD are the register addresses; A+D and NOP write nothing here
                // (Hypothesis for A+D: the manual says REGLIST cannot use it).
                if (desc <= gifdesc::Xyz3 && desc != gifdesc::Reserved) gs_.writeRegister(desc, half);
                advance();
            }
            break;
        default: // IMAGE (2) and disabled (3, same as IMAGE)
            gs_.writeRegister(gsreg::HwReg, q.lo);
            gs_.writeRegister(gsreg::HwReg, q.hi);
            if (--loopsLeft_ == 0) inTag_ = false;
            break;
        }
    }
}

} // namespace p3fes::graphics
