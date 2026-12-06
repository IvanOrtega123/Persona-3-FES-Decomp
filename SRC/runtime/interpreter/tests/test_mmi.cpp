// R5900 multimedia (MMI) instructions and the pipeline-1 HI1/LO1 operations.
#include "interp_test_support.hpp"

using namespace itest;
using namespace itest::enc;
using p3fes::ee::GuestGpr;

namespace {

GuestGpr q(u64 lo, u64 hi)
{
    GuestGpr g;
    g.ud[0] = lo;
    g.ud[1] = hi;
    return g;
}

// Words / halfwords from least significant.
GuestGpr w4(u32 a, u32 b, u32 c, u32 d) { return q(u64{a} | (u64{b} << 32), u64{c} | (u64{d} << 32)); }
GuestGpr h8(std::array<std::uint16_t, 8> h)
{
    GuestGpr g;
    for (unsigned n = 0; n < 8; ++n) g.setU16(n, h[n]);
    return g;
}

// rs = $1, rt = $2, rd = $3
struct Mmi : Cpu {
    GuestGpr run(u32 word, const GuestGpr& rs, const GuestGpr& rt)
    {
        g(1) = rs;
        g(2) = rt;
        exec(word);
        return g(3);
    }
};

} // namespace

TEST_CASE("mmi.pipeline1_hi_lo")
{
    Mmi c;
    c.x(1) = static_cast<u64>(-3);
    c.x(2) = 0x40000000;
    c.exec(mmi(0x18, 1, 2, 3));                  // mult1
    CHECK_EQ(c.s().lo.ud[1], 0x40000000u);
    CHECK_EQ(c.s().hi.ud[1], ~0ull);
    CHECK_EQ(c.x(3), 0x40000000u);
    CHECK_EQ(c.s().lo.ud[0], 0u);                // pipeline 0 untouched
    c.exec(mmi(0x19, 1, 2, 3));                  // multu1
    CHECK_EQ(c.s().hi.ud[1], 0x3FFFFFFFu);
    c.x(4) = 7;
    c.x(5) = static_cast<u64>(-2);
    c.exec(mmi(0x1A, 4, 5, 0));                  // div1
    CHECK_EQ(c.s().lo.ud[1], static_cast<u64>(-3));
    CHECK_EQ(c.s().hi.ud[1], 1u);
    c.exec(mmi(0x1B, 4, 5, 0));                  // divu1
    CHECK_EQ(c.s().hi.ud[1], 7u);
    c.x(6) = 0xABCDEF;
    c.exec(mmi(0x11, 6, 0, 0));                  // mthi1
    c.exec(mmi(0x13, 4, 0, 0));                  // mtlo1
    c.exec(mmi(0x10, 0, 0, 7));                  // mfhi1
    c.exec(mmi(0x12, 0, 0, 8));                  // mflo1
    CHECK_EQ(c.x(7), 0xABCDEFu);
    CHECK_EQ(c.x(8), 7u);
}

TEST_CASE("mmi.madd")
{
    Mmi c;
    c.s().hi.ud[0] = 0;
    c.s().lo.ud[0] = 0xFFFFFFFFu;                // HI:LO = 0x00000000_FFFFFFFF
    c.x(1) = 2;
    c.x(2) = 3;
    c.exec(mmi(0x00, 1, 2, 3));                  // madd: + 6 = 0x1_00000005
    CHECK_EQ(c.s().lo.ud[0], 5u);
    CHECK_EQ(c.s().hi.ud[0], 1u);
    CHECK_EQ(c.x(3), 5u);
    c.x(1) = 0xFFFFFFFFu;                         // unsigned 2^32 - 1
    c.exec(mmi(0x01, 1, 2, 3));                  // maddu: 0x1_00000005 + 3*(2^32-1) = 0x4_00000002
    CHECK_EQ(c.s().lo.ud[0], 2u);
    CHECK_EQ(c.s().hi.ud[0], 4u);
    c.s().lo.ud[1] = 10;
    c.x(1) = static_cast<u64>(-1);
    c.exec(mmi(0x20, 1, 2, 3));                  // madd1: 10 + (-3)
    CHECK_EQ(c.s().lo.ud[1], 7u);
    CHECK_EQ(c.s().hi.ud[1], 0u);
    c.exec(mmi(0x21, 0, 2, 3));                  // maddu1: + 0
    CHECK_EQ(c.x(3), 7u);
}

TEST_CASE("mmi.plzcw_and_shifts")
{
    Mmi c;
    CHECK(c.run(mmi(0x04, 1, 0, 3), w4(0x00000001u, 0xFFFF0000u, 0, 0), {}).ud[0] == (u64{15} << 32 | 30u));
    const GuestGpr v = h8({0x8001, 0x0002, 0x7FFF, 0xFFFF, 0, 0x1000, 0x8000, 0x0100});
    CHECK(c.run(mmi(0x34, 0, 2, 3, 4), {}, v) == h8({0x0010, 0x0020, 0xFFF0, 0xFFF0, 0, 0x0000, 0x0000, 0x1000})); // psllh
    CHECK(c.run(mmi(0x36, 0, 2, 3, 4), {}, v) == h8({0x0800, 0x0000, 0x07FF, 0x0FFF, 0, 0x0100, 0x0800, 0x0010})); // psrlh
    CHECK(c.run(mmi(0x37, 0, 2, 3, 4), {}, v) == h8({0xF800, 0x0000, 0x07FF, 0xFFFF, 0, 0x0100, 0xF800, 0x0010})); // psrah
    const GuestGpr w = w4(0x80000001u, 1, 0x7FFFFFFFu, 0xF0000000u);
    CHECK(c.run(mmi(0x3C, 0, 2, 3, 4), {}, w) == w4(0x10, 0x10, 0xFFFFFFF0u, 0));                            // psllw
    CHECK(c.run(mmi(0x3E, 0, 2, 3, 4), {}, w) == w4(0x08000000u, 0, 0x07FFFFFFu, 0x0F000000u));             // psrlw
    CHECK(c.run(mmi(0x3F, 0, 2, 3, 4), {}, w) == w4(0xF8000000u, 0, 0x07FFFFFFu, 0xFF000000u));             // psraw
    const GuestGpr n = w4(1, 4, 33, 0);
    const GuestGpr x = w4(0x80000001u, 0, 0x80000001u, 0);
    CHECK(c.run(mmi2(0x02, 1, 2, 3), n, x) == q(0x0000000000000002ull, 0x0000000000000002ull));  // psllvw
    CHECK(c.run(mmi2(0x03, 1, 2, 3), n, x) == q(0x0000000040000000ull, 0x0000000040000000ull));  // psrlvw
    CHECK(c.run(mmi3(0x03, 1, 2, 3), n, x) == q(0xFFFFFFFFC0000000ull, 0xFFFFFFFFC0000000ull));  // psravw
}

TEST_CASE("mmi.word_arithmetic")
{
    Mmi c;
    const GuestGpr a = w4(0x7FFFFFFFu, 0x80000000u, 5, 0xFFFFFFFFu);
    const GuestGpr b = w4(1, 1, 7, 1);
    CHECK(c.run(mmi0(0x00, 1, 2, 3), a, b) == w4(0x80000000u, 0x80000001u, 12, 0));              // paddw
    CHECK(c.run(mmi0(0x01, 1, 2, 3), a, b) == w4(0x7FFFFFFEu, 0x7FFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFFEu)); // psubw
    CHECK(c.run(mmi0(0x10, 1, 2, 3), a, b) == w4(0x7FFFFFFFu, 0x80000001u, 12, 0));              // paddsw
    CHECK(c.run(mmi0(0x11, 1, 2, 3), a, b) == w4(0x7FFFFFFEu, 0x80000000u, 0xFFFFFFFEu, 0xFFFFFFFEu)); // psubsw
    CHECK(c.run(mmi1(0x10, 1, 2, 3), a, b) == w4(0x80000000u, 0x80000001u, 12, 0xFFFFFFFFu));     // padduw
    CHECK(c.run(mmi1(0x11, 1, 2, 3), a, b) == w4(0x7FFFFFFEu, 0x7FFFFFFFu, 0, 0xFFFFFFFEu));      // psubuw
    CHECK(c.run(mmi0(0x02, 1, 2, 3), a, b) == w4(~0u, 0, 0, 0));                                  // pcgtw
    CHECK(c.run(mmi0(0x03, 1, 2, 3), a, b) == w4(0x7FFFFFFFu, 1, 7, 1));                          // pmaxw
    CHECK(c.run(mmi1(0x03, 1, 2, 3), a, b) == w4(1, 0x80000000u, 5, 0xFFFFFFFFu));                // pminw
    CHECK(c.run(mmi1(0x02, 1, 2, 3), a, w4(0x7FFFFFFFu, 0, 5, 0)) == w4(~0u, 0, ~0u, 0));         // pceqw
    CHECK(c.run(mmi1(0x01, 0, 2, 3), {}, a) == w4(0x7FFFFFFFu, 0x7FFFFFFFu, 5, 1));               // pabsw (saturates)
}

TEST_CASE("mmi.halfword_and_byte_arithmetic")
{
    Mmi c;
    const GuestGpr a = h8({0x7FFF, 0x8000, 5, 0xFFFF, 1, 2, 3, 4});
    const GuestGpr b = h8({1, 1, 7, 1, 1, 1, 1, 1});
    CHECK(c.run(mmi0(0x04, 1, 2, 3), a, b) == h8({0x8000, 0x8001, 12, 0, 2, 3, 4, 5}));                 // paddh
    CHECK(c.run(mmi0(0x05, 1, 2, 3), a, b) == h8({0x7FFE, 0x7FFF, 0xFFFE, 0xFFFE, 0, 1, 2, 3}));         // psubh
    CHECK(c.run(mmi0(0x14, 1, 2, 3), a, b) == h8({0x7FFF, 0x8001, 12, 0, 2, 3, 4, 5}));                 // paddsh
    CHECK(c.run(mmi0(0x15, 1, 2, 3), a, b) == h8({0x7FFE, 0x8000, 0xFFFE, 0xFFFE, 0, 1, 2, 3}));         // psubsh
    CHECK(c.run(mmi1(0x14, 1, 2, 3), a, b) == h8({0x8000, 0x8001, 12, 0xFFFF, 2, 3, 4, 5}));            // padduh
    CHECK(c.run(mmi1(0x15, 1, 2, 3), a, b) == h8({0x7FFE, 0x7FFF, 0, 0xFFFE, 0, 1, 2, 3}));              // psubuh
    CHECK(c.run(mmi0(0x06, 1, 2, 3), a, b) == h8({0xFFFF, 0, 0, 0, 0, 0xFFFF, 0xFFFF, 0xFFFF}));         // pcgth
    CHECK(c.run(mmi0(0x07, 1, 2, 3), a, b) == h8({0x7FFF, 1, 7, 1, 1, 2, 3, 4}));                        // pmaxh
    CHECK(c.run(mmi1(0x07, 1, 2, 3), a, b) == h8({1, 0x8000, 5, 0xFFFF, 1, 1, 1, 1}));                   // pminh
    CHECK(c.run(mmi1(0x06, 1, 2, 3), a, b) == h8({0, 0, 0, 0, 0xFFFF, 0, 0, 0}));                        // pceqh
    CHECK(c.run(mmi1(0x05, 0, 2, 3), {}, a) == h8({0x7FFF, 0x7FFF, 5, 1, 1, 2, 3, 4}));                  // pabsh
    CHECK(c.run(mmi1(0x04, 1, 2, 3), a, b) == h8({0x7FFE, 0x7FFF, 0xFFFE, 0xFFFE, 2, 3, 4, 5}));         // padsbh

    const GuestGpr x = q(0x00000000FF807F01ull, 0);
    const GuestGpr y = q(0x0000000001010101ull, 0);
    CHECK(c.run(mmi0(0x08, 1, 2, 3), x, y) == q(0x0000000000818002ull, 0));    // paddb
    CHECK(c.run(mmi0(0x09, 1, 2, 3), x, y) == q(0x00000000FE7F7E00ull, 0));    // psubb
    CHECK(c.run(mmi0(0x18, 1, 2, 3), x, y) == q(0x0000000000817F02ull, 0));    // paddsb: 0x7F+1 saturates
    CHECK(c.run(mmi0(0x19, 1, 2, 3), x, y) == q(0x00000000FE807E00ull, 0));    // psubsb: 0x80-1 saturates
    CHECK(c.run(mmi1(0x18, 1, 2, 3), x, y) == q(0x00000000FF818002ull, 0));    // paddub: 0xFF+1 saturates
    CHECK(c.run(mmi1(0x19, 1, 2, 3), x, y) == q(0x00000000FE7F7E00ull, 0));    // psubub
    CHECK(c.run(mmi0(0x0A, 1, 2, 3), x, y) == q(0x000000000000FF00ull, 0));    // pcgtb
    CHECK(c.run(mmi1(0x0A, 1, 2, 3), x, y) == q(0xFFFFFFFF000000FFull, 0xFFFFFFFFFFFFFFFFull)); // pceqb
}

TEST_CASE("mmi.logic")
{
    Mmi c;
    const GuestGpr a = q(0xF0F0F0F0F0F0F0F0ull, 0x00000000FFFFFFFFull);
    const GuestGpr b = q(0xFF00FF00FF00FF00ull, 0x0F0F0F0F0F0F0F0Full);
    CHECK(c.run(mmi2(0x12, 1, 2, 3), a, b) == q(0xF000F000F000F000ull, 0x000000000F0F0F0Full)); // pand
    CHECK(c.run(mmi3(0x12, 1, 2, 3), a, b) == q(0xFFF0FFF0FFF0FFF0ull, 0x0F0F0F0FFFFFFFFFull)); // por
    CHECK(c.run(mmi2(0x13, 1, 2, 3), a, b) == q(0x0FF00FF00FF00FF0ull, 0x0F0F0F0FF0F0F0F0ull)); // pxor
    CHECK(c.run(mmi3(0x13, 1, 2, 3), a, b) == q(0x000F000F000F000Full, 0xF0F0F0F000000000ull)); // pnor
}

TEST_CASE("mmi.rearrangement")
{
    Mmi c;
    const GuestGpr a = w4(0xA0, 0xA1, 0xA2, 0xA3);
    const GuestGpr b = w4(0xB0, 0xB1, 0xB2, 0xB3);
    CHECK(c.run(mmi0(0x12, 1, 2, 3), a, b) == w4(0xB0, 0xA0, 0xB1, 0xA1)); // pextlw
    CHECK(c.run(mmi1(0x12, 1, 2, 3), a, b) == w4(0xB2, 0xA2, 0xB3, 0xA3)); // pextuw
    CHECK(c.run(mmi0(0x13, 1, 2, 3), a, b) == w4(0xB0, 0xB2, 0xA0, 0xA2)); // ppacw
    CHECK(c.run(mmi2(0x0E, 1, 2, 3), a, b) == w4(0xB0, 0xB1, 0xA0, 0xA1)); // pcpyld
    CHECK(c.run(mmi3(0x0E, 1, 2, 3), a, b) == w4(0xA2, 0xA3, 0xB2, 0xB3)); // pcpyud
    CHECK(c.run(mmi2(0x1E, 0, 2, 3), {}, b) == w4(0xB2, 0xB1, 0xB0, 0xB3)); // pexew
    CHECK(c.run(mmi3(0x1E, 0, 2, 3), {}, b) == w4(0xB0, 0xB2, 0xB1, 0xB3)); // pexcw
    CHECK(c.run(mmi2(0x1F, 0, 2, 3), {}, b) == w4(0xB1, 0xB2, 0xB0, 0xB3)); // prot3w

    const GuestGpr ha = h8({0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7});
    const GuestGpr hb = h8({0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7});
    CHECK(c.run(mmi0(0x16, 1, 2, 3), ha, hb) == h8({0xB0, 0xA0, 0xB1, 0xA1, 0xB2, 0xA2, 0xB3, 0xA3})); // pextlh
    CHECK(c.run(mmi1(0x16, 1, 2, 3), ha, hb) == h8({0xB4, 0xA4, 0xB5, 0xA5, 0xB6, 0xA6, 0xB7, 0xA7})); // pextuh
    CHECK(c.run(mmi0(0x17, 1, 2, 3), ha, hb) == h8({0xB0, 0xB2, 0xB4, 0xB6, 0xA0, 0xA2, 0xA4, 0xA6})); // ppach
    CHECK(c.run(mmi2(0x0A, 1, 2, 3), ha, hb) == h8({0xB0, 0xA4, 0xB1, 0xA5, 0xB2, 0xA6, 0xB3, 0xA7})); // pinth
    CHECK(c.run(mmi3(0x0A, 1, 2, 3), ha, hb) == h8({0xB0, 0xA0, 0xB2, 0xA2, 0xB4, 0xA4, 0xB6, 0xA6})); // pinteh
    CHECK(c.run(mmi3(0x1B, 0, 2, 3), {}, hb) == h8({0xB0, 0xB0, 0xB0, 0xB0, 0xB4, 0xB4, 0xB4, 0xB4})); // pcpyh
    CHECK(c.run(mmi2(0x1A, 0, 2, 3), {}, hb) == h8({0xB2, 0xB1, 0xB0, 0xB3, 0xB6, 0xB5, 0xB4, 0xB7})); // pexeh
    CHECK(c.run(mmi2(0x1B, 0, 2, 3), {}, hb) == h8({0xB3, 0xB2, 0xB1, 0xB0, 0xB7, 0xB6, 0xB5, 0xB4})); // prevh
    CHECK(c.run(mmi3(0x1A, 0, 2, 3), {}, hb) == h8({0xB0, 0xB2, 0xB1, 0xB3, 0xB4, 0xB6, 0xB5, 0xB7})); // pexch

    const GuestGpr ba = q(0x0706050403020100ull, 0x0F0E0D0C0B0A0908ull);
    const GuestGpr bb = q(0x1716151413121110ull, 0x1F1E1D1C1B1A1918ull);
    CHECK(c.run(mmi0(0x1A, 1, 2, 3), ba, bb) == q(0x0313021201110010ull, 0x0717061605150414ull)); // pextlb
    CHECK(c.run(mmi1(0x1A, 1, 2, 3), ba, bb) == q(0x0B1B0A1A09190818ull, 0x0F1F0E1E0D1D0C1Cull)); // pextub
    CHECK(c.run(mmi0(0x1B, 1, 2, 3), ba, bb) == q(0x1E1C1A1816141210ull, 0x0E0C0A0806040200ull)); // ppacb

    // 1-5-5-5 colour expansion and packing.
    const GuestGpr rgb = w4(0x0000FFFFu, 0x00008421u, 0x00007C00u, 0);
    CHECK(c.run(mmi0(0x1E, 0, 2, 3), {}, rgb) == w4(0x80F8F8F8u, 0x80080808u, 0x00F80000u, 0)); // pext5
    CHECK(c.run(mmi0(0x1F, 0, 2, 3), {}, w4(0x80F8F8F8u, 0x80080808u, 0x00F80000u, 0)) == rgb); // ppac5
}

TEST_CASE("mmi.qfsrv_funnel_shift")
{
    Mmi c;
    const GuestGpr hiPart = q(0x1716151413121110ull, 0x1F1E1D1C1B1A1918ull);
    const GuestGpr loPart = q(0x0706050403020100ull, 0x0F0E0D0C0B0A0908ull);
    c.s().sa = 3;                                // 3 bytes
    CHECK(c.run(mmi1(0x1B, 1, 2, 3), hiPart, loPart) == q(0x0A09080706050403ull, 0x1211100F0E0D0C0Bull));
    c.s().sa = 8;
    CHECK(c.run(mmi1(0x1B, 1, 2, 3), hiPart, loPart) == q(0x0F0E0D0C0B0A0908ull, 0x1716151413121110ull));
    c.s().sa = 0;
    CHECK(c.run(mmi1(0x1B, 1, 2, 3), hiPart, loPart) == loPart);
}

TEST_CASE("mmi.hi_lo_parallel_moves")
{
    Mmi c;
    const GuestGpr v = w4(0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u);
    c.g(1) = v;
    c.exec(mmi3(0x08, 1, 0, 0));                 // pmthi
    c.exec(mmi3(0x09, 1, 0, 0));                 // pmtlo
    c.exec(mmi2(0x08, 0, 0, 3));                 // pmfhi
    CHECK(c.g(3) == v);
    c.exec(mmi2(0x09, 0, 0, 4));                 // pmflo
    CHECK(c.g(4) == v);

    c.s().lo = w4(0xA0, 0xA1, 0xA2, 0xA3);
    c.s().hi = w4(0xB0, 0xB1, 0xB2, 0xB3);
    c.exec(mmi(0x30, 0, 0, 3, 0)); CHECK(c.g(3) == w4(0xA0, 0xB0, 0xA2, 0xB2)); // pmfhl.lw
    c.exec(mmi(0x30, 0, 0, 3, 1)); CHECK(c.g(3) == w4(0xA1, 0xB1, 0xA3, 0xB3)); // pmfhl.uw
    c.s().lo = w4(0x00010002u, 0x00030004u, 0x00050006u, 0x00070008u);
    c.s().hi = w4(0x000A000Bu, 0x000C000Du, 0x000E000Fu, 0x00100011u);
    c.exec(mmi(0x30, 0, 0, 3, 3));                                              // pmfhl.lh
    CHECK(c.g(3) == h8({0x0002, 0x0004, 0x000B, 0x000D, 0x0006, 0x0008, 0x000F, 0x0011}));
    c.s().lo = w4(0x00012345u, 0xFFFF8000u, 5, 0xFFFF0000u);
    c.s().hi = w4(0x00000001u, 0x7FFFu, 0xFFFFFFFFu, 0);
    c.exec(mmi(0x30, 0, 0, 3, 4));                                              // pmfhl.sh
    CHECK(c.g(3) == h8({0x7FFF, 0x8000, 0x0001, 0x7FFF, 0x0005, 0x8000, 0xFFFF, 0x0000}));
    c.s().lo = w4(0xFFFFFFFFu, 0, 5, 0);
    c.s().hi = w4(0x00000000u, 0, 0xFFFFFFFFu, 0);
    c.exec(mmi(0x30, 0, 0, 3, 2));                                              // pmfhl.slw
    CHECK(c.g(3) == q(0x000000007FFFFFFFull, 0xFFFFFFFF80000000ull));
    c.g(1) = w4(1, 2, 3, 4);
    c.s().lo = w4(9, 9, 9, 9);
    c.s().hi = w4(9, 9, 9, 9);
    c.exec(mmi(0x31, 1, 0, 0, 0));                                              // pmthl.lw
    CHECK(c.s().lo == w4(1, 9, 3, 9));
    CHECK(c.s().hi == w4(2, 9, 4, 9));
}

TEST_CASE("mmi.parallel_word_multiply_divide")
{
    Mmi c;
    const GuestGpr a = w4(static_cast<u32>(-3), 99, 0x10000u, 99);
    const GuestGpr b = w4(0x40000000u, 99, 0x10000u, 99);
    CHECK(c.run(mmi2(0x0C, 1, 2, 3), a, b) == q(0xFFFFFFFF40000000ull, 0x0000000100000000ull)); // pmultw
    CHECK(c.s().lo == q(0x0000000040000000ull, 0));
    CHECK(c.s().hi == q(0xFFFFFFFFFFFFFFFFull, 1));
    c.run(mmi2(0x00, 1, 2, 3), a, b);                                                          // pmaddw: doubles it
    CHECK(c.g(3) == q(0xFFFFFFFE80000000ull, 0x0000000200000000ull));
    c.run(mmi2(0x04, 1, 2, 3), a, b);                                                          // pmsubw: back
    CHECK(c.g(3) == q(0xFFFFFFFF40000000ull, 0x0000000100000000ull));
    c.s().lo = q(0, 0);
    c.s().hi = q(0, 0);
    CHECK(c.run(mmi3(0x0C, 1, 2, 3), a, b) == q(0x3FFFFFFF40000000ull, 0x0000000100000000ull)); // pmultuw
    CHECK(c.run(mmi3(0x00, 1, 2, 3), a, b) == q(0x7FFFFFFE80000000ull, 0x0000000200000000ull)); // pmadduw

    const GuestGpr n = w4(7, 0, static_cast<u32>(-7), 0);
    const GuestGpr d = w4(static_cast<u32>(-2), 0, 0, 0);
    c.run(mmi2(0x0D, 1, 2, 0), n, d);                                                          // pdivw
    CHECK(c.s().lo == q(static_cast<u64>(-3), 1));                                            // -7 / 0 -> 1
    CHECK(c.s().hi == q(1, static_cast<u64>(-7)));
    c.run(mmi3(0x0D, 1, 2, 0), n, d);                                                          // pdivuw
    CHECK(c.s().lo == q(0, ~0ull));
    CHECK(c.s().hi == q(7, static_cast<u64>(-7)));
    c.run(mmi2(0x1D, 1, 2, 0), w4(7, static_cast<u32>(-9), 100, 0x80000000u), h8({0xFFFE, 0, 0, 0, 0, 0, 0, 0})); // pdivbw by -2
    CHECK(c.s().lo == w4(static_cast<u32>(-3), 4, static_cast<u32>(-50), 0x40000000u));
    CHECK(c.s().hi == w4(1, static_cast<u32>(-1), 0, 0));
}

TEST_CASE("mmi.parallel_halfword_multiply")
{
    Mmi c;
    const GuestGpr a = h8({1, 2, 3, 4, 5, 6, 7, 0xFFFF});
    const GuestGpr b = h8({10, 20, 30, 40, 50, 60, 70, 80});
    c.run(mmi2(0x1C, 1, 2, 3), a, b);                                    // pmulth
    CHECK(c.s().lo == w4(10, 40, 250, 360));
    CHECK(c.s().hi == w4(90, 160, 490, static_cast<u32>(-80)));
    CHECK(c.g(3) == w4(10, 90, 250, 490));
    c.run(mmi2(0x10, 1, 2, 3), a, b);                                    // pmaddh: doubles
    CHECK(c.s().lo == w4(20, 80, 500, 720));
    CHECK(c.g(3) == w4(20, 180, 500, 980));
    c.run(mmi2(0x14, 1, 2, 3), a, b);                                    // pmsubh: back
    CHECK(c.s().hi == w4(90, 160, 490, static_cast<u32>(-80)));
    c.run(mmi2(0x11, 1, 2, 3), a, b);                                    // phmadh
    CHECK(c.g(3) == w4(50, 250, 610, 410));
    CHECK(c.s().lo == w4(50, 40, 610, 360));                             // odd words: second product
    c.run(mmi2(0x15, 1, 2, 3), a, b);                                    // phmsbh
    CHECK(c.g(3) == w4(30, 70, 110, static_cast<u32>(-570)));
    CHECK(c.s().lo == w4(30, ~40u, 110, ~360u));
}
