#include "support/test_framework.hpp"

#include "p3fes/graphics/vif.hpp"

#include <cstring>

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

TEST_CASE("vif: DIRECT reaches GIF PATH2, MPG fills micro memory, UNPACK stays in step")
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
    CHECK_EQ(vif.unpacks(), 1u);
    CHECK_EQ(vif.dataMemory()[0], 1u);
    CHECK_EQ(vif.dataMemory()[12], 4u);

    // MSKPATH3 through the FIFO window; MSCAL starts VU1.
    graphics::Vif1::Fifo fifo(vif);
    fifo.write({graphics::kVif1FifoBase, graphics::kVif1FifoBase, 16}, words(vifcode(0x06, 0, 0x8000), vifcode(0x14), 0, 0));
    CHECK(vif.path3Masked());
    CHECK_EQ(vif.vu1().programsRun(), 1u);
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

TEST_CASE("gif unit: MSKPATH3 0 then 1 lets one held PATH3 packet through; other VIFcodes run the rest")
{
    graphics::GsCore gs;
    graphics::GifUnit gif(gs);
    graphics::Vif1 vif(gif);
    vif.word(vifcode(0x06, 0, 0x8000)); // mask
    // Three packets of PATH3 data: two FOGCOL writes (two tags, EOP on the second), then one
    // FOGCOL write, then one more.
    const std::uint64_t ad1 = 1 | (1ull << 60), ad1Eop = ad1 | (1ull << 15);
    gif.receive(std::vector<U128>{U128{ad1, 0xE}, U128{1, graphics::gsreg::FogCol}, U128{ad1Eop, 0xE},
                                  U128{2, graphics::gsreg::FogCol}, U128{ad1Eop, 0xE}, U128{3, graphics::gsreg::FogCol},
                                  U128{ad1Eop, 0xE}, U128{4, graphics::gsreg::FogCol}});
    CHECK_EQ(gif.path3Held(), 8u);
    // As SLES-55354's title screen does: unmask and mask again with nothing in between.
    vif.word(vifcode(0x06, 0, 0));
    vif.word(vifcode(0x06, 0, 0x8000));
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 2u); // the first packet (both tags), no more
    CHECK_EQ(gif.path3Held(), 4u);
    vif.word(vifcode(0x06, 0, 0));
    vif.word(vifcode(0x00)); // NOP takes no time
    vif.word(vifcode(0x06, 0, 0x8000));
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 3u);
    CHECK_EQ(gif.path3Held(), 2u);
    // Unmasked across another VIFcode (FLUSHA): PATH3 sends everything.
    vif.word(vifcode(0x06, 0, 0));
    vif.word(vifcode(0x13));
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 4u);
    CHECK_EQ(gif.path3Held(), 0u);

    // A packet cut by the DMA: the mask waits for its end, which arrives later.
    vif.word(vifcode(0x06, 0, 0x8000));
    gif.receive(std::vector<U128>{U128{ad1, 0xE}, U128{5, graphics::gsreg::FogCol}});
    vif.word(vifcode(0x06, 0, 0));
    vif.word(vifcode(0x06, 0, 0x8000));
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 5u);
    gif.receive(std::vector<U128>{U128{ad1Eop, 0xE}, U128{6, graphics::gsreg::FogCol}, U128{ad1Eop, 0xE},
                                  U128{7, graphics::gsreg::FogCol}});
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 6u); // the rest of the cut packet, then held
    CHECK_EQ(gif.path3Held(), 2u);
    gif.runPath3(); // still masked: nothing moves
    CHECK_EQ(gif.path3Held(), 2u);
}

TEST_CASE("vif: UNPACK formats, skipping write, STMOD offset, STMASK, FLG with the double buffer")
{
    graphics::GsCore gs;
    graphics::GifUnit gif(gs);
    graphics::Vif1 vif(gif);
    auto quadWord = [&](unsigned q, unsigned lane) {
        std::uint32_t v = 0;
        std::memcpy(&v, vif.dataMemory().data() + q * 16 + lane * 4, 4);
        return v;
    };
    // CL 2, WL 1 (skipping): V3-16 signed x2 at 0x10 -> quads 0x10 and 0x12; 3 halfwords each.
    vif.word(vifcode(0x01, 0, 0x0102));
    vif.word(vifcode(0x69, 2, 0x10));
    vif.word(0x0002FFFFu); // -1, 2
    vif.word(0x00040003u); // 3, 4 (second vector starts at 4)
    vif.word(0x00000005u); // 5, padding
    CHECK_EQ(quadWord(0x10, 0), 0xFFFFFFFFu);
    CHECK_EQ(quadWord(0x10, 1), 2u);
    CHECK_EQ(quadWord(0x10, 2), 3u);
    CHECK_EQ(quadWord(0x12, 0), 4u);
    CHECK_EQ(quadWord(0x12, 1), 5u);
    CHECK_EQ(quadWord(0x11, 0), 0u);

    // STMOD offset + STROW; STMASK lane w = COL, lane z protected; V4-8 unsigned x1 at 0x20.
    vif.word(vifcode(0x01, 0, 0x0101));
    vif.word(vifcode(0x05, 0, 1));
    vif.word(vifcode(0x30));
    for (std::uint32_t r : {100u, 200u, 300u, 400u}) vif.word(r);
    vif.word(vifcode(0x31));
    for (std::uint32_t c : {7u, 8u, 9u, 10u}) vif.word(c);
    vif.word(vifcode(0x20));
    vif.word((3u << 4) | (2u << 6)); // cycle 0: x data, y data, z protect, w COL
    std::memset(vif.vu1().data().data() + 0x20 * 16, 0xEE, 16);
    vif.word(vifcode(0x7E, 1, 0x4020)); // m, V4-8, USN
    vif.word(0x04030201u);
    CHECK_EQ(quadWord(0x20, 0), 101u);
    CHECK_EQ(quadWord(0x20, 1), 202u);
    CHECK_EQ(quadWord(0x20, 2), 0xEEEEEEEEu);
    CHECK_EQ(quadWord(0x20, 3), 7u);
    vif.word(vifcode(0x05, 0, 0));

    // V4-5 colour.
    vif.word(vifcode(0x6F, 1, 0x30));
    vif.word(0x0000801Fu);
    CHECK_EQ(quadWord(0x30, 0), 0xF8u);
    CHECK_EQ(quadWord(0x30, 3), 0x80u);

    // BASE 0x100, OFFSET 0x80: TOPS = BASE; after MSCAL TOP = 0x100, TOPS = 0x180; FLG adds TOPS.
    vif.word(vifcode(0x03, 0, 0x100));
    vif.word(vifcode(0x02, 0, 0x80));
    CHECK_EQ(vif.tops(), 0x100u);
    // A one-pair program that ends at once (E bit, then a NOP delay slot).
    vif.word(vifcode(0x4A, 2, 0));
    for (std::uint32_t m : {0x8000033Cu, 0x400002FFu, 0x8000033Cu, 0x000002FFu}) vif.word(m);
    vif.word(vifcode(0x14, 0, 0));
    CHECK_EQ(vif.top(), 0x100u);
    CHECK_EQ(vif.tops(), 0x180u);
    vif.word(vifcode(0x6C, 1, 0x8000 | 2));
    for (std::uint32_t d : {1u, 2u, 3u, 4u}) vif.word(d);
    CHECK_EQ(quadWord(0x182, 3), 4u);
}

TEST_CASE("vif: a VU1 microprogram XGKICKs an UNPACKed GIF packet to PATH1")
{
    graphics::GsCore gs;
    graphics::GifUnit gif(gs);
    graphics::Vif1 vif(gif);
    // MPG: xgkick vi0 with the E bit, then a NOP delay slot.
    vif.word(vifcode(0x4A, 2, 0));
    for (std::uint32_t m : {0x800006FCu, 0x400002FFu, 0x8000033Cu, 0x000002FFu}) vif.word(m);
    // UNPACK V4-32 x2 at 0: GIFtag (A+D, NLOOP 1, EOP) and FOGCOL = 0x123456.
    vif.word(vifcode(0x01, 0, 0x0101));
    vif.word(vifcode(0x6C, 2, 0));
    for (std::uint32_t d : {1u | (1u << 15), 1u << 28, 0xEu, 0u, 0x123456u, 0u, std::uint32_t{graphics::gsreg::FogCol}, 0u}) vif.word(d);
    vif.word(vifcode(0x15, 0, 0)); // MSCALF 0
    CHECK_EQ(gs.reg(graphics::gsreg::FogCol), 0x123456u);
    CHECK_EQ(vif.kicks(), 1u);
    CHECK(gif.path(1).packetEnded());
    CHECK(!vif.vu1().unsupported().has_value());
}
