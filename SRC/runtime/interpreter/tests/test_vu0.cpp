// COP2: transfers, lqc2/sqc2, bc2*, and VU0 macro-mode operations with MAC/status/clip flags.
#include "interp_test_support.hpp"

#include <cstring>

using namespace itest;
using namespace itest::enc;
using p3fes::ee::GuestVector;
using p3fes::interp::StopReason;

namespace {

constexpr u32 X = 8, Y = 4, Z = 2, W = 1, XYZW = 15; // dest bits

GuestVector v4(u32 x, u32 y, u32 z, u32 w) { return GuestVector{{x, y, z, w}}; }

struct Vu : Cpu {
    GuestVector& vf(unsigned n) { return state->vu0.vf[n]; }
    GuestVector& acc() { return state->vu0.acc; }
    u32& ccr(unsigned n) { return state->vu0.ccr[n]; }
    u32 mac() { return ccr(17); }
    u32 status() { return ccr(16); }
};

constexpr u32 m1 = fl::minusOne;

} // namespace

TEST_CASE("vu0.transfers_and_hardwired")
{
    Vu c;
    c.g(1).ud[0] = 0x4000000040400000ull;
    c.g(1).ud[1] = 0x3F80000040800000ull;
    c.exec(cop(2, 5, 1, 4));                     // qmtc2 $1, $vf4
    CHECK(c.vf(4) == v4(fl::three, fl::two, fl::four, fl::one));
    c.exec(cop(2, 1, 2, 4));                     // qmfc2 $2, $vf4
    CHECK(c.g(2) == c.g(1));
    c.exec(cop(2, 5, 1, 0));                     // qmtc2 into vf0: discarded
    CHECK(c.vf(0) == v4(0, 0, 0, fl::one));
    c.x(3) = 0x12345;
    c.exec(cop(2, 6, 3, 5));                     // ctc2 vi5: 16 bits
    CHECK_EQ(c.ccr(5), 0x2345u);
    c.exec(cop(2, 2, 4, 5));                     // cfc2
    CHECK_EQ(c.x(4), 0x2345u);
    c.x(3) = 0x3FFFFFFFu;
    c.exec(cop(2, 6, 3, 20));                    // ctc2 R
    CHECK_EQ(c.ccr(20), 0x3FFFFFFFu);
    c.x(3) = 0xFFFu;
    c.ccr(16) = 0x00Fu;
    c.exec(cop(2, 6, 3, 16));                    // ctc2 status: sticky bits only
    CHECK_EQ(c.ccr(16), 0xFCFu);
    c.exec(cop(2, 6, 3, 0));                     // vi0 stays zero
    CHECK_EQ(c.ccr(0), 0u);
    CHECK(c.stop(cop(2, 6, 3, 28)).reason == StopReason::Unimplemented); // FBRST needs the VU module
}

TEST_CASE("vu0.lqc2_sqc2")
{
    Vu c;
    c.x(1) = 0x00200000u;
    c.mem.store128(0x00200010u, p3fes::runtime::U128{0x4000000040400000ull, 0x3F80000040800000ull});
    c.exec(i(54, 1, 7, 0x10));                   // lqc2 $vf7, 0x10($1)
    CHECK(c.vf(7) == v4(fl::three, fl::two, fl::four, fl::one));
    c.exec(i(62, 1, 7, 0x40));                   // sqc2
    CHECK_EQ(c.mem.load64(0x00200040u), 0x4000000040400000ull);
    CHECK(c.stop(i(54, 1, 7, 0x18)).exception == p3fes::ee::ExcCode::AdEL); // lqc2 does not mask
}

TEST_CASE("vu0.bc2_branches")
{
    for (const u32 sub : {0u, 1u, 2u, 3u}) {
        Vu c;                                    // VU0 idle: bc2f taken, bc2t not
        c.program({cop(2, 8, sub, 0, 4), kNop});
        c.step();
        const bool taken = c.s().inDelaySlot == 1 && c.s().nextPc == kBase + 20;
        CHECK_EQ(taken, (sub & 1u) == 0);
    }
}

TEST_CASE("vu0.fmac_forms_and_dest_mask")
{
    Vu c;
    c.vf(1) = v4(fl::one, fl::two, fl::three, fl::four);
    c.vf(2) = v4(fl::two, fl::two, fl::two, fl::half);
    c.vf(3) = v4(0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u);
    c.exec(vu1(40, X | Z, 2, 1, 3));             // vadd.xz vf3, vf1, vf2
    CHECK(c.vf(3) == v4(fl::three, 0x22222222u, 0x40A00000u, 0x44444444u));
    c.exec(vu1(3, XYZW, 2, 1, 3));               // vaddw: + vf2.w (0.5)
    CHECK(c.vf(3) == v4(0x3FC00000u, 0x40200000u, 0x40600000u, 0x40900000u));
    c.exec(vu1(44, XYZW, 2, 1, 3));              // vsub
    CHECK(c.vf(3) == v4(m1, 0, fl::one, 0x40600000u));
    c.exec(vu1(42, XYZW, 2, 1, 3));              // vmul
    CHECK(c.vf(3) == v4(fl::two, fl::four, fl::six, fl::two));
    c.ccr(22) = fl::two;                         // Q
    c.ccr(21) = fl::three;                       // I
    c.exec(vu1(28, XYZW, 0, 1, 3)); CHECK(c.vf(3) == v4(fl::two, fl::four, fl::six, 0x41000000u)); // vmulq
    c.exec(vu1(30, XYZW, 0, 1, 3)); CHECK(c.vf(3) == v4(fl::three, fl::six, 0x41100000u, 0x41400000u)); // vmuli
    c.exec(vu1(32, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::three);   // vaddq
    c.exec(vu1(34, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::four);    // vaddi
    c.exec(vu1(36, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], m1);          // vsubq
    c.exec(vu1(38, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], 0xC0000000u); // vsubi
    c.exec(vu1(4, X, 2, 1, 3)); CHECK_EQ(c.vf(3).f[0], m1);           // vsubx
    c.exec(vu1(24, Y, 2, 1, 3)); CHECK_EQ(c.vf(3).f[1], fl::four);    // vmulx
    c.exec(vu1(16, XYZW, 2, 1, 3)); CHECK(c.vf(3) == v4(fl::two, fl::two, fl::three, fl::four)); // vmaxx
    c.exec(vu1(21, XYZW, 2, 1, 3)); CHECK(c.vf(3) == v4(fl::one, fl::two, fl::two, fl::two));    // vminiy
    c.exec(vu1(29, XYZW, 0, 1, 3)); CHECK(c.vf(3) == v4(fl::three, fl::three, fl::three, fl::four)); // vmaxi
    c.exec(vu1(31, XYZW, 0, 1, 3)); CHECK(c.vf(3) == v4(fl::one, fl::two, fl::three, fl::three)); // vminii
    c.exec(vu1(43, XYZW, 2, 1, 3)); CHECK(c.vf(3) == v4(fl::two, fl::two, fl::three, fl::four)); // vmax
    c.exec(vu1(47, XYZW, 2, 1, 3)); CHECK(c.vf(3) == v4(fl::one, fl::two, fl::two, fl::half));   // vmini
}

TEST_CASE("vu0.accumulator_forms")
{
    Vu c;
    c.vf(1) = v4(fl::one, fl::two, fl::three, fl::four);
    c.vf(2) = v4(fl::two, fl::two, fl::two, fl::two);
    c.ccr(22) = fl::two;
    c.ccr(21) = fl::two;
    const auto accx = [&] { return c.acc().f[0]; };
    c.exec(vu2(42, X, 2, 1)); CHECK_EQ(accx(), fl::two);          // vmula: 1*2
    c.exec(vu2(41, X, 2, 1)); CHECK_EQ(accx(), fl::four);         // vmadda: 2 + 2
    c.exec(vu2(45, X, 2, 1)); CHECK_EQ(accx(), fl::two);          // vmsuba: 4 - 2
    c.exec(vu2(40, X, 2, 1)); CHECK_EQ(accx(), fl::three);        // vadda: 1 + 2
    c.exec(vu2(44, X, 2, 1)); CHECK_EQ(accx(), m1);               // vsuba: 1 - 2
    c.exec(vu2(0, X, 2, 1)); CHECK_EQ(accx(), fl::three);         // vaddax
    c.exec(vu2(4, X, 2, 1)); CHECK_EQ(accx(), m1);                // vsubax
    c.exec(vu2(24, X, 2, 1)); CHECK_EQ(accx(), fl::two);          // vmulax
    c.exec(vu2(8, X, 2, 1)); CHECK_EQ(accx(), fl::four);          // vmaddax
    c.exec(vu2(12, X, 2, 1)); CHECK_EQ(accx(), fl::two);          // vmsubax
    c.exec(vu2(28, X, 0, 1)); CHECK_EQ(accx(), fl::two);          // vmulaq
    c.exec(vu2(33, X, 0, 1)); CHECK_EQ(accx(), fl::four);         // vmaddaq
    c.exec(vu2(37, X, 0, 1)); CHECK_EQ(accx(), fl::two);          // vmsubaq
    c.exec(vu2(32, X, 0, 1)); CHECK_EQ(accx(), fl::three);        // vaddaq
    c.exec(vu2(36, X, 0, 1)); CHECK_EQ(accx(), m1);               // vsubaq
    c.exec(vu2(30, X, 0, 1)); CHECK_EQ(accx(), fl::two);          // vmulai
    c.exec(vu2(35, X, 0, 1)); CHECK_EQ(accx(), fl::four);         // vmaddai
    c.exec(vu2(39, X, 0, 1)); CHECK_EQ(accx(), fl::two);          // vmsubai
    c.exec(vu2(34, X, 0, 1)); CHECK_EQ(accx(), fl::three);        // vaddai
    c.exec(vu2(38, X, 0, 1)); CHECK_EQ(accx(), m1);               // vsubai
    // fd forms that read ACC: ACC.x = -1.
    c.exec(vu1(41, X, 2, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::one);         // vmadd: -1 + 2
    c.exec(vu1(45, X, 2, 1, 3)); CHECK_EQ(c.vf(3).f[0], 0xC0400000u);     // vmsub: -1 - 2
    c.exec(vu1(8, X, 2, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::one);          // vmaddx
    c.exec(vu1(12, X, 2, 1, 3)); CHECK_EQ(c.vf(3).f[0], 0xC0400000u);     // vmsubx
    c.exec(vu1(33, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::one);         // vmaddq
    c.exec(vu1(37, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], 0xC0400000u);     // vmsubq
    c.exec(vu1(35, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::one);         // vmaddi
    c.exec(vu1(39, X, 0, 1, 3)); CHECK_EQ(c.vf(3).f[0], 0xC0400000u);     // vmsubi
    // vmaxx/vminix broadcast forms already covered; max/mini with bc forms:
    c.exec(vu1(20, X, 2, 1, 3)); CHECK_EQ(c.vf(3).f[0], fl::one);         // vminix
}

TEST_CASE("vu0.mac_and_status_flags")
{
    Vu c;
    c.vf(1) = v4(fl::one, fl::two, 0x7F7FFFFFu, 0x00800000u);
    c.vf(2) = v4(fl::one, fl::three, fl::four, fl::half);
    c.exec(vu1(44, X | Y, 2, 1, 3));             // vsub.xy: x = 0 (Z), y = -1 (S)
    CHECK_EQ(c.mac(), 0x0008u | 0x0040u);        // Zx, Sy
    CHECK_EQ(c.status() & 0x3CFu, 0x003u | 0x0C0u); // Z, S and their sticky bits
    c.exec(vu1(42, Z | W, 2, 1, 3));             // vmul.zw: z overflows, w underflows
    CHECK_EQ(c.vf(3).f[2], fl::max);
    CHECK_EQ(c.vf(3).f[3], 0u);
    CHECK_EQ(c.mac(), 0x2000u | 0x0101u);        // Oz, Uw + Zw (x/y nibbles cleared)
    CHECK_EQ(c.status() & 0xFu, 0xDu);           // Z, U, O (S cleared)
    CHECK_EQ(c.status() & 0x3C0u, 0x3C0u);       // all four sticky bits accumulated
    c.exec(vu1(43, XYZW, 2, 1, 3));              // vmax does not touch MAC
    CHECK_EQ(c.mac(), 0x2101u);
}

TEST_CASE("vu0.moves_conversions_and_outer_product")
{
    Vu c;
    c.vf(1) = v4(fl::one, fl::two, fl::three, m1);
    c.exec(vu2(48, X | W, 2, 1)); CHECK(c.vf(2) == v4(fl::one, 0, 0, m1));                     // vmove
    c.exec(vu2(49, XYZW, 2, 1)); CHECK(c.vf(2) == v4(fl::two, fl::three, m1, fl::one));       // vmr32
    c.exec(vu2(29, XYZW, 2, 1)); CHECK(c.vf(2) == v4(fl::one, fl::two, fl::three, fl::one));  // vabs
    c.vf(4) = v4(0x3FC00000u, 0xC0300000u, 0x4F000000u, 0x3D800000u); // 1.5, -2.75, 2^31, 1/16
    c.exec(vu2(20, XYZW, 5, 4)); CHECK(c.vf(5) == v4(1, 0xFFFFFFFEu, 0x7FFFFFFFu, 0));        // vftoi0
    c.exec(vu2(21, XYZW, 5, 4)); CHECK(c.vf(5) == v4(24, 0xFFFFFFD4u, 0x7FFFFFFFu, 1));       // vftoi4
    c.exec(vu2(22, X, 5, 4)); CHECK_EQ(c.vf(5).f[0], 6144u);                                  // vftoi12
    c.exec(vu2(23, X, 5, 4)); CHECK_EQ(c.vf(5).f[0], 49152u);                                 // vftoi15
    c.vf(6) = v4(24, 6144, 49152, 3);
    c.exec(vu2(16, W, 7, 6)); CHECK_EQ(c.vf(7).f[3], fl::three);                              // vitof0
    c.exec(vu2(17, X, 7, 6)); CHECK_EQ(c.vf(7).f[0], 0x3FC00000u);                            // vitof4
    c.exec(vu2(18, Y, 7, 6)); CHECK_EQ(c.vf(7).f[1], 0x3FC00000u);                            // vitof12
    c.exec(vu2(19, Z, 7, 6)); CHECK_EQ(c.vf(7).f[2], 0x3FC00000u);                            // vitof15

    // Cross product: (1,0,0) x (0,1,0) = (0,0,1) via vopmula + vopmsub.
    c.vf(8) = v4(fl::one, 0, 0, 0);
    c.vf(9) = v4(0, fl::one, 0, 0);
    c.exec(vu2(46, X | Y | Z, 9, 8));            // vopmula ACC = vf8.yzx * vf9.zxy
    c.exec(vu1(46, X | Y | Z, 8, 9, 10));        // vopmsub vf10 = ACC - vf9.yzx * vf8.zxy
    CHECK_EQ(c.vf(10).f[0], 0u);
    CHECK_EQ(c.vf(10).f[1], 0u);
    CHECK_EQ(c.vf(10).f[2], fl::one);
}

TEST_CASE("vu0.clip")
{
    Vu c;
    c.vf(1) = v4(fl::two, 0xC0000000u, fl::half, 0);    // x = 2, y = -2, z = 0.5
    c.vf(2) = v4(0, 0, 0, m1);                           // |w| = 1
    c.ccr(18) = 0x3Fu;
    c.exec(vu2(31, 14, 2, 1));                           // vclipw.xyz vf1, vf2w
    CHECK_EQ(c.ccr(18), (0x3Fu << 6) | 0x01u | 0x08u);   // +x and -y
}

TEST_CASE("vu0.fdiv_unit")
{
    Vu c;
    c.vf(1) = v4(fl::one, fl::four, 0, 0xC0800000u);
    c.vf(2) = v4(fl::three, 0, fl::four, 0);
    c.exec(vu2(56, (0u << 2) | 0u, 2, 1));       // vdiv Q, vf1.x, vf2.x = 1/3
    CHECK_EQ(c.ccr(22), 0x3EAAAAAAu);
    c.exec(vu2(56, (1u << 2) | 1u, 2, 1));       // vdiv Q, vf1.y, vf2.y = 4/0
    CHECK_EQ(c.ccr(22), fl::max);
    CHECK_EQ(c.status() & 0xC30u, 0x820u);       // D and DS
    c.exec(vu2(57, (2u << 2), 2, 0));            // vsqrt Q, vf2.z = 2
    CHECK_EQ(c.ccr(22), fl::two);
    CHECK_EQ(c.status() & 0x30u, 0u);            // I/D cleared, sticky kept
    c.exec(vu2(57, (3u << 2), 1, 0));            // vsqrt Q, vf1.w (-4): invalid
    CHECK_EQ(c.ccr(22), fl::two);
    CHECK_EQ(c.status() & 0x410u, 0x410u);
    c.exec(vu2(58, (2u << 2) | 0u, 2, 1));       // vrsqrt Q, vf1.x / sqrt(vf2.z) = 0.5
    CHECK_EQ(c.ccr(22), fl::half);
    c.exec(vu2(59, 0, 0, 0));                    // vwaitq
    c.exec(vu2(47, 0, 0, 0));                    // vnop
}

TEST_CASE("vu0.integer_unit")
{
    Vu c;
    c.ccr(1) = 5;
    c.ccr(2) = 3;
    c.exec(vu1(48, 0, 2, 1, 3)); CHECK_EQ(c.ccr(3), 8u);       // viadd vi3, vi1, vi2
    c.exec(vu1(49, 0, 1, 2, 3)); CHECK_EQ(c.ccr(3), 0xFFFEu);  // visub vi3, vi2, vi1
    c.exec(vu1(52, 0, 2, 1, 3)); CHECK_EQ(c.ccr(3), 1u);       // viand
    c.exec(vu1(53, 0, 2, 1, 3)); CHECK_EQ(c.ccr(3), 7u);       // vior
    c.exec(vu1(50, 0, 4, 1, 0x1F)); CHECK_EQ(c.ccr(4), 4u);    // viaddi vi4, vi1, -1
    c.exec(vu1(48, 0, 2, 1, 0)); CHECK_EQ(c.ccr(0), 0u);       // vi0 is hardwired
    c.vf(5) = v4(0, 0x0001FFFEu, 0, 0);
    c.exec(vu2(60, (1u << 2) | 1u, 6, 5)); CHECK_EQ(c.ccr(6), 0xFFFEu);        // vmtir vi6, vf5.y
    c.exec(vu2(61, X | W, 7, 6)); CHECK(c.vf(7) == v4(0xFFFFFFFEu, 0, 0, 0xFFFFFFFEu)); // vmfir: sign-extends
}

TEST_CASE("vu0.data_memory")
{
    Vu c;
    c.vf(1) = v4(0x11u, 0x22u, 0x33u, 0x44u);
    c.ccr(2) = 4;
    c.exec(vu2(53, XYZW, 2, 1));                 // vsqi vf1, (vi2++)
    CHECK_EQ(c.ccr(2), 5u);
    std::uint32_t word = 0;
    std::memcpy(&word, c.vu0Data.data() + 4 * 16 + 8, 4);
    CHECK_EQ(word, 0x33u);
    c.exec(vu2(55, XYZW, 2, 1));                 // vsqd vf1, (--vi2): writes quad 4 again
    CHECK_EQ(c.ccr(2), 4u);
    c.exec(vu2(52, X | Y, 3, 2));                // vlqi vf3, (vi2++)
    CHECK(c.vf(3) == v4(0x11u, 0x22u, 0, 0));
    CHECK_EQ(c.ccr(2), 5u);
    c.exec(vu2(54, Z, 3, 2));                    // vlqd vf3, (--vi2)
    CHECK_EQ(c.vf(3).f[2], 0x33u);
    c.ccr(7) = 0xBEEF;
    c.exec(vu2(63, W, 7, 2));                    // viswr.w vi7, (vi2)
    std::memcpy(&word, c.vu0Data.data() + 4 * 16 + 12, 4);
    CHECK_EQ(word, 0xBEEFu);
    c.exec(vu2(62, W, 8, 2));                    // vilwr.w vi8, (vi2)
    CHECK_EQ(c.ccr(8), 0xBEEFu);

    Vu n;
    n.interp.environment().vu0Data = {};
    CHECK(n.stop(vu2(52, X, 3, 2)).reason == StopReason::Unimplemented);
}

TEST_CASE("vu0.random_unit")
{
    Vu c;
    c.vf(1) = v4(0x12345678u, 0, 0, 0);
    c.exec(vu2(66, 0, 0, 1));                    // vrinit R, vf1.x
    CHECK_EQ(c.ccr(20), 0x3F800000u | 0x00345678u);
    c.exec(vu2(65, X | Y, 2, 0));                // vrget
    CHECK_EQ(c.vf(2).f[1], 0x3FB45678u);
    c.exec(vu2(67, 0, 0, 1));                    // vrxor R ^= vf1.x
    CHECK_EQ(c.ccr(20), 0x3F800000u);
    c.ccr(20) = 0x3F800010u;                     // bit 4 set, bit 22 clear: feedback 1
    c.exec(vu2(64, X, 3, 0));                    // vrnext
    CHECK_EQ(c.ccr(20), 0x3F800021u);
    CHECK_EQ(c.vf(3).f[0], 0x3F800021u);
}

TEST_CASE("vu0.microprogram_calls_need_the_vu_module")
{
    Vu c;
    CHECK(c.stop(vu1(56, 0, 0, 0, 0) | (0x10u << 6)).reason == StopReason::Unimplemented);
    u32 started = 0;
    c.interp.environment().vu0CallMicro = [&started](u32 address) { started = address; return true; };
    c.exec(vu1(56, 0, 0, 0, 0x10));              // vcallms 0x10 -> byte 0x80
    CHECK_EQ(started, 0x80u);
    c.ccr(27) = 0x20;
    c.exec(vu1(57, 0, 0, 0, 0));                 // vcallmsr: CMSAR0
    CHECK_EQ(started, 0x100u);
}
