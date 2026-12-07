#include "support/test_framework.hpp"

#include "p3fes/graphics/gif.hpp"
#include "p3fes/graphics/gs_privileged.hpp"

#include <vector>

using namespace p3fes;
using graphics::GifUnpacker;
using graphics::GsCore;
using graphics::Psm;
using runtime::U128;
namespace gsreg = graphics::gsreg;

namespace {

U128 tag(std::uint32_t nloop, bool eop, std::uint32_t flg, std::uint32_t nreg, std::uint64_t regs, bool pre = false,
         std::uint32_t prim = 0)
{
    U128 q;
    q.lo = nloop | (std::uint64_t{eop} << 15) | (std::uint64_t{pre} << 46) | (std::uint64_t{prim} << 47) |
           (std::uint64_t{flg} << 58) | (std::uint64_t{nreg & 0xFu} << 60);
    q.hi = regs;
    return q;
}

U128 ad(std::uint8_t reg, std::uint64_t data) { return {data, reg}; }

std::uint64_t bitbltbuf(std::uint32_t sbp, std::uint32_t sbw, Psm spsm, std::uint32_t dbp, std::uint32_t dbw, Psm dpsm)
{
    return sbp | (std::uint64_t{sbw} << 16) | (std::uint64_t{static_cast<std::uint8_t>(spsm)} << 24) |
           (std::uint64_t{dbp} << 32) | (std::uint64_t{dbw} << 48) | (std::uint64_t{static_cast<std::uint8_t>(dpsm)} << 56);
}

std::uint64_t trxpos(std::uint32_t sx, std::uint32_t sy, std::uint32_t dx, std::uint32_t dy, std::uint32_t dir = 0)
{
    return sx | (std::uint64_t{sy} << 16) | (std::uint64_t{dx} << 32) | (std::uint64_t{dy} << 48) |
           (std::uint64_t{dir} << 59);
}

std::uint64_t trxreg(std::uint32_t w, std::uint32_t h) { return w | (std::uint64_t{h} << 32); }

// A+D packet that sets up a host -> local transfer.
std::vector<U128> setupHostWrite(Psm psm, std::uint32_t dbp, std::uint32_t dbw, std::uint32_t x, std::uint32_t y,
                                 std::uint32_t w, std::uint32_t h)
{
    return {tag(4, false, 0, 1, 0xE), ad(gsreg::BitBltBuf, bitbltbuf(0, 0, Psm::Ct32, dbp, dbw, psm)),
            ad(gsreg::TrxPos, trxpos(0, 0, x, y)), ad(gsreg::TrxReg, trxreg(w, h)), ad(gsreg::TrxDir, 0)};
}

} // namespace

TEST_CASE("gif: an IMAGE packet uploads PSMCT32 pixels through HWREG")
{
    GsCore gs;
    GifUnpacker gif(gs);
    gif.consume(setupHostWrite(Psm::Ct32, 0, 1, 10, 20, 4, 2));
    CHECK(gs.hostWriteActive());
    const std::vector<U128> image = {tag(2, true, 2, 0, 0), {0x0000000200000001ull, 0x0000000400000003ull},
                                     {0x0000000600000005ull, 0x0000000800000007ull}};
    gif.consume(image);
    CHECK(!gs.hostWriteActive());
    CHECK(gif.packetEnded());
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 10, 20), 1u);
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 13, 20), 4u);
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 10, 21), 5u);
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 13, 21), 8u);
    CHECK(!gs.unsupported().has_value());
}

TEST_CASE("gif: 24-bit and 4-bit uploads are packed back to back")
{
    GsCore gs;
    GifUnpacker gif(gs);
    gs.memory().writePixel(Psm::Ct32, 0, 1, 1, 0, 0x80000000u); // alpha must survive a CT24 write
    gif.consume(setupHostWrite(Psm::Ct24, 0, 1, 0, 0, 4, 1));
    // 4 pixels x 3 bytes = 12 bytes; the last 4 bytes of the quadword are past the transfer.
    gif.consume(std::vector<U128>{tag(1, true, 2, 0, 0), {0x5544332211AABBCCull, 0xFFFFFFFF99887766ull}});
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 0, 0), 0xAABBCCu);
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 1, 0), 0x80332211u);
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 2, 0), 0x665544u);
    CHECK_EQ(gs.memory().readPixel(Psm::Ct32, 0, 1, 3, 0), 0x998877u);
    CHECK(!gs.hostWriteActive());

    gif.consume(setupHostWrite(Psm::T4, 32, 2, 0, 0, 32, 1));
    gif.consume(std::vector<U128>{tag(1, true, 2, 0, 0), {0x76543210FEDCBA98ull, 0x0123456789ABCDEFull}});
    CHECK_EQ(gs.memory().readPixel(Psm::T4, 32, 2, 0, 0), 0x8u);
    CHECK_EQ(gs.memory().readPixel(Psm::T4, 32, 2, 15, 0), 0x7u);
    CHECK_EQ(gs.memory().readPixel(Psm::T4, 32, 2, 16, 0), 0xFu);
    CHECK_EQ(gs.memory().readPixel(Psm::T4, 32, 2, 31, 0), 0x0u);
}

TEST_CASE("gs: local -> host returns what host -> local wrote, local -> local copies")
{
    GsCore gs;
    GifUnpacker gif(gs);
    gif.consume(setupHostWrite(Psm::Ct16, 64, 1, 3, 5, 8, 1));
    gif.consume(std::vector<U128>{tag(1, true, 2, 0, 0), {0x4444333322221111ull, 0x8888777766665555ull}});
    gif.consume(std::vector<U128>{tag(4, true, 0, 1, 0xE), ad(gsreg::BitBltBuf, bitbltbuf(64, 1, Psm::Ct16, 0, 0, Psm::Ct32)),
                                  ad(gsreg::TrxPos, trxpos(3, 5, 0, 0)), ad(gsreg::TrxReg, trxreg(8, 1)),
                                  ad(gsreg::TrxDir, 1)});
    CHECK_EQ(gs.popHostRead().value_or(0), 0x4444333322221111ull);
    CHECK_EQ(gs.popHostRead().value_or(0), 0x8888777766665555ull);
    CHECK(!gs.popHostRead().has_value());

    // Copy the 8x1 strip into a PSMZ16 buffer elsewhere: same pixel size, different layout.
    gif.consume(std::vector<U128>{tag(4, true, 0, 1, 0xE), ad(gsreg::BitBltBuf, bitbltbuf(64, 1, Psm::Ct16, 200, 1, Psm::Z16)),
                                  ad(gsreg::TrxPos, trxpos(3, 5, 0, 1)), ad(gsreg::TrxReg, trxreg(8, 1)),
                                  ad(gsreg::TrxDir, 2)});
    CHECK_EQ(gs.memory().readPixel(Psm::Z16, 200, 1, 0, 1), 0x1111u);
    CHECK_EQ(gs.memory().readPixel(Psm::Z16, 200, 1, 7, 1), 0x8888u);
    CHECK(!gs.unsupported().has_value());

    // A copy between pixel sizes is reported, not guessed.
    gif.consume(std::vector<U128>{tag(2, true, 0, 1, 0xE), ad(gsreg::BitBltBuf, bitbltbuf(64, 1, Psm::Ct16, 0, 1, Psm::Ct32)),
                                  ad(gsreg::TrxDir, 2)});
    CHECK(gs.unsupported().has_value());
}

TEST_CASE("gif: PACKED conversions, Q latch, ADC and primitive assembly")
{
    GsCore gs;
    std::vector<graphics::GsPrimitive> prims;
    gs.setPrimitiveListener([&](const graphics::GsPrimitive& p) { prims.push_back(p); });
    GifUnpacker gif(gs);
    gs.writeRegister(gsreg::PrModeCont, 1);
    // PRE sets PRIM = sprite with TME (bit 4); regs: ST, RGBAQ, UV, XYZ2 (descriptors 2,1,3,5).
    const std::uint64_t regs = 0x2 | (0x1 << 4) | (0x3 << 8) | (0x5 << 12);
    std::vector<U128> p = {tag(2, true, 0, 4, regs, true, 6 | (1 << 4))};
    for (int v = 0; v < 2; ++v) {
        p.push_back({0x3F8000003F000000ull, 0x40000000ull});               // S 0.5, T 1.0, Q 2.0
        p.push_back({0x00000022u | (0x33ull << 32), 0x44u | (0x80ull << 32)}); // R 22 G 33 B 44 A 80
        p.push_back({0x0010u | (0x0020ull << 32), 0});                      // U 0x10, V 0x20
        p.push_back({0x1000u + v * 0x100u | (0x2000ull << 32), 0x12345678u}); // X, Y, Z
    }
    gif.consume(p);
    CHECK_EQ(gs.reg(gsreg::Prim), 0x16u);
    CHECK_EQ(gs.reg(gsreg::Rgbaq), 0x4000000080443322ull);
    CHECK_EQ(gs.reg(gsreg::Uv), 0x00200010u);
    CHECK_EQ(prims.size(), 1u);
    CHECK(prims[0].type == graphics::PrimType::Sprite);
    CHECK_EQ(prims[0].attributes, 0x10u);
    CHECK_EQ(prims[0].vertices[0].xyz, 0x1234567820001000ull);
    CHECK_EQ(prims[0].vertices[1].xyz, 0x1234567820001100ull);

    // A new tag resets Q to 1.0 for RGBAQ without a preceding ST.
    gif.consume(std::vector<U128>{tag(1, true, 0, 1, 0x1), {0x01, 0}});
    CHECK_EQ(gs.reg(gsreg::Rgbaq) >> 32, 0x3F800000ull);

    // Triangle strip of 4 vertices = 2 triangles; ADC (bit 111) makes XYZF2 an XYZF3 (no kick).
    prims.clear();
    gs.writeRegister(gsreg::Prim, 4);
    const auto xyzf = [](std::uint32_t x, bool adc) {
        return U128{x, (std::uint64_t{0xABCDEF} << 4) | (std::uint64_t{0x7F} << 36) | (std::uint64_t{adc} << 47)};
    };
    gif.consume(std::vector<U128>{tag(5, true, 0, 1, 0x4), xyzf(1, false), xyzf(2, false), xyzf(3, true), xyzf(4, false),
                                  xyzf(5, false)});
    CHECK_EQ(prims.size(), 2u); // (1,2,3) suppressed by ADC; (2,3,4) and (3,4,5) drawn
    CHECK_EQ(gs.reg(gsreg::Xyzf3), 0x7FABCDEF00000003ull);
    CHECK_EQ(prims[0].vertices[0].xyz & 0xFFFF, 2u);
    CHECK_EQ(prims[1].vertices[2].xyz & 0xFFFF, 5u);
    CHECK_EQ(prims[1].vertices[2].fog, 0x7Fu);
    CHECK_EQ(gs.primitivesAssembled(), 3u);
}

TEST_CASE("gif: REGLIST pads odd counts; packets may arrive split")
{
    GsCore gs;
    GifUnpacker gif(gs);
    // NREG 3 x NLOOP 1 = three 64-bit words in two quadwords; the fourth word is padding.
    const std::uint64_t regs = gsreg::Tex0_1 | (gsreg::Clamp_1 << 4) | (0xF << 8);
    const std::vector<U128> all = {tag(1, false, 1, 3, regs), {0x1111, 0x2222}, {0x3333, 0xDEAD},
                                   tag(1, true, 0, 1, 0xE), ad(gsreg::Fog, 0x55ull << 56)};
    for (const auto& q : all) gif.consume(q); // one quadword at a time
    CHECK_EQ(gs.reg(gsreg::Tex0_1), 0x1111u);
    CHECK_EQ(gs.reg(gsreg::Clamp_1), 0x2222u);
    CHECK_EQ(gs.reg(gsreg::Fog), 0x55ull << 56);
    CHECK(gif.packetEnded());
    CHECK_EQ(gif.tagsRead(), 2u);
}

TEST_CASE("gs: SIGNAL, FINISH and LABEL reach CSR and SIGLBLID")
{
    kernel::Intc intc;
    graphics::GsPrivileged priv(intc);
    GsCore gs(&priv);
    GifUnpacker gif(gs);
    gif.consume(std::vector<U128>{tag(3, true, 0, 1, 0xE), ad(gsreg::Signal, 0x0000FFFF00001234ull),
                                  ad(gsreg::Label, 0xFFFFFFFF0000ABCDull), ad(gsreg::Finish, 0)});
    CHECK((priv.csr() & graphics::csr::Signal) != 0);
    CHECK((priv.csr() & graphics::csr::Finish) != 0);
    const auto sig = priv.read({graphics::kGsSigLblId, graphics::kGsSigLblId, 8}).lo;
    CHECK_EQ(sig, 0x0000ABCD00001234ull);
    // Unknown register addresses are reported.
    gs.writeRegister(0x30, 1);
    CHECK(gs.unsupported().has_value());
}
