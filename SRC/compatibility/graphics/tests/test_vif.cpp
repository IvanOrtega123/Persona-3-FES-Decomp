#include "support/test_framework.hpp"

#include "p3fes/graphics/vif.hpp"

using namespace p3fes;
using graphics::vifDataWords;
using runtime::U128;

namespace {

constexpr std::uint32_t vifcode(std::uint32_t cmd, std::uint32_t num = 0, std::uint32_t imm = 0)
{
    return (cmd << 24) | (num << 16) | imm;
}

U128 words(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d)
{
    return {a | (std::uint64_t{b} << 32), c | (std::uint64_t{d} << 32)};
}

} // namespace

TEST_CASE("vif: data sizes of VIFcodes")
{
    CHECK_EQ(vifDataWords(vifcode(0x00), 0), 0u);
    CHECK_EQ(vifDataWords(vifcode(0x20), 0), 1u);
    CHECK_EQ(vifDataWords(vifcode(0x30), 0), 4u);
    CHECK_EQ(vifDataWords(vifcode(0x4A, 3), 0), 6u);
    CHECK_EQ(vifDataWords(vifcode(0x4A, 0), 0), 512u);
    CHECK_EQ(vifDataWords(vifcode(0x50, 0, 2), 0), 8u);
    CHECK_EQ(vifDataWords(vifcode(0x51, 0, 0), 0), 65536u * 4u);
    // UNPACK V4-32 (0x6C) x 4 = 16 words; V3-16 (0x69) x 3 = 9 halfword triples = 4.5 -> 5 words;
    // V4-5 (0x6F) x 2 = 1 word; V2-8 (0x66) x 5 = 10 bytes -> 3 words.
    CHECK_EQ(vifDataWords(vifcode(0x6C, 4), 0x0101), 16u);
    CHECK_EQ(vifDataWords(vifcode(0x69, 3), 0x0101), 5u);
    CHECK_EQ(vifDataWords(vifcode(0x6F, 2), 0x0101), 1u);
    CHECK_EQ(vifDataWords(vifcode(0x66, 5), 0x0101), 3u);
    // Filling write (WL 4 > CL 1): NUM 8 writes 8 vectors but reads CL*(8/4) = 2.
    CHECK_EQ(vifDataWords(vifcode(0x6C, 8), 0x0401), 8u);
}

TEST_CASE("vif: DIRECT reaches GIF PATH2, MPG fills micro memory, UNPACK is skipped in step")
{
    graphics::GsCore gs;
    graphics::GifUnit gif(gs);
    graphics::Vif1 vif(gif);
    // STCYCL 1/1, UNPACK V4-32 x1 (4 data words), MPG 1 instruction at 8, then DIRECT 2 qw:
    // a GIFtag (A+D, NLOOP 1, EOP) and an A+D write of FOGCOL.
    const std::uint64_t gifTagLo = 1 | (1ull << 15) | (1ull << 60);
    vif.receive(std::vector<U128>{
        words(vifcode(0x01, 0, 0x0101), vifcode(0x6C, 1), 1, 2), words(3, 4, vifcode(0x4A, 1, 1), 0xDDCCBBAA),
        words(0x44332211, vifcode(0x00), vifcode(0x00), vifcode(0x50, 0, 2)),
        U128{gifTagLo, 0xE}, U128{0x00123456, graphics::gsreg::FogCol}});
    CHECK_EQ(vif.cycle(), 0x0101u);
    CHECK_EQ(vif.microMemory()[8], 0xAAu);
    CHECK_EQ(vif.microMemory()[15], 0x44u);
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 0x123456u);
    CHECK(gif.path(2).packetEnded());
    CHECK_EQ(vif.skipped().at("UNPACK"), 1u);
    CHECK(vif.unsupported().has_value());

    // MSKPATH3 through the FIFO window; MSCAL is reported.
    graphics::Vif1::Fifo fifo(vif);
    fifo.write({graphics::kVif1FifoBase, graphics::kVif1FifoBase, 16}, words(vifcode(0x06, 0, 0x8000), vifcode(0x14), 0, 0));
    CHECK(vif.path3Masked());
    CHECK_EQ(vif.skipped().at("MSCAL"), 1u);
}

TEST_CASE("gif unit: GIF_CTRL reset drops a half-read packet; DMA feeds PATH3")
{
    graphics::GsCore gs;
    graphics::GifUnit gif(gs);
    gif.receive(std::vector<U128>{U128{2 | (1ull << 60), 0xE}, U128{7, graphics::gsreg::FogCol}});
    CHECK(!gif.path(3).betweenTags());
    gif.write({graphics::kGifRegBase, graphics::kGifRegBase, 4}, {1, 0});
    CHECK(gif.path(3).betweenTags());
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 7u);
}

TEST_CASE("gif unit: MSKPATH3 shows in GIF_STAT.M3P and holds PATH3 data until unmasked")
{
    graphics::GsCore gs;
    graphics::GifUnit gif(gs);
    graphics::Vif1 vif(gif);
    graphics::Vif1::Fifo fifo(vif);
    const runtime::MmioAccess stat{graphics::kGifRegBase + 0x20, graphics::kGifRegBase + 0x20, 4};
    // As SLES-55354 does at 0x004D6704: sq 0x06008000 to the VIF1 FIFO, then poll GIF_STAT bit 1.
    fifo.write({graphics::kVif1FifoBase, graphics::kVif1FifoBase, 16}, words(vifcode(0x06, 0, 0x8000), 0, 0, 0));
    CHECK_EQ(gif.read(stat).lo & 2u, 2u);
    gif.receive(std::vector<U128>{U128{1 | (1ull << 15) | (1ull << 60), 0xE}, U128{9, graphics::gsreg::FogCol}});
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 0u);
    CHECK_EQ(gif.path3Held(), 2u);
    CHECK_EQ((gif.read(stat).lo >> 24) & 0x1Fu, 2u); // FQC
    gif.write({graphics::kGifRegBase + 0x10, graphics::kGifRegBase + 0x10, 4}, {4, 0}); // GIF_MODE.IMT
    CHECK_EQ(gif.read(stat).lo & 0xFu, 6u);
    vif.word(vifcode(0x06, 0, 0)); // unmask
    CHECK_EQ(gif.read(stat).lo & 2u, 0u);
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 9u);
    CHECK_EQ(gif.read(stat).lo >> 24, 0u);
}
