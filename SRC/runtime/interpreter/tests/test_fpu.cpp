// COP1 (FPU): transfers, arithmetic with PS2 rounding/clamping, flags, compares, branches.
#include "interp_test_support.hpp"

using namespace itest;
using namespace itest::enc;
namespace f31 = p3fes::ee::fcr31;

namespace {
struct Fpu : Cpu {
    u32& f(unsigned n) { return state->fpu.fpr[n]; }
    u32& fcr() { return state->fpu.fcr31; }
    u32& acc() { return state->fpu.acc; }
    // fd = $f3, fs = $f1, ft = $f2
    u32 op(u32 funct, u32 fs, u32 ft)
    {
        f(1) = fs;
        f(2) = ft;
        exec(fpu(funct, 2, 1, 3));
        return f(3);
    }
};
} // namespace

TEST_CASE("fpu.transfers")
{
    Fpu c;
    c.x(1) = 0x12345678BF800000ull;
    c.exec(cop(1, 4, 1, 5));                     // mtc1
    CHECK_EQ(c.f(5), fl::minusOne);
    c.exec(cop(1, 0, 2, 5));                     // mfc1: sign-extended
    CHECK_EQ(c.x(2), 0xFFFFFFFFBF800000ull);
    c.x(3) = 0x00800000u;
    c.exec(cop(1, 6, 3, 31));                    // ctc1 FCR31
    CHECK_EQ(c.fcr(), 0x00800000u);
    c.exec(cop(1, 2, 4, 31));                    // cfc1 FCR31
    CHECK_EQ(c.x(4), 0x00800000u);
    c.exec(cop(1, 2, 4, 0));                     // cfc1 FCR0
    CHECK_EQ(c.x(4), p3fes::ee::kFcr0Value);
    c.exec(fpu(6, 0, 5, 6));                     // mov.s
    CHECK_EQ(c.f(6), fl::minusOne);
}

TEST_CASE("fpu.arithmetic_and_flags")
{
    Fpu c;
    CHECK_EQ(c.op(0, fl::one, fl::two), fl::three);          // add.s
    CHECK_EQ(c.op(0, fl::one, 0x33C00000u), fl::one);        // add.s rounds toward zero
    CHECK_EQ(c.op(1, fl::one, fl::three), 0xC0000000u);      // sub.s
    CHECK_EQ(c.op(2, fl::two, fl::three), fl::six);          // mul.s
    CHECK_EQ(c.fcr() & (f31::O | f31::U), 0u);
    CHECK_EQ(c.op(2, 0x7F7FFFFFu, fl::four), fl::max);       // overflow clamps to +max
    CHECK_EQ(c.fcr() & (f31::O | f31::SO), f31::O | f31::SO);
    CHECK_EQ(c.op(2, 0x00800000u, fl::half), 0u);            // underflow flushes to zero
    CHECK_EQ(c.fcr() & (f31::O | f31::U | f31::SU | f31::SO), f31::U | f31::SU | f31::SO); // O cleared, sticky kept
    CHECK_EQ(c.op(3, fl::two, fl::three), 0x3F2AAAAAu);      // div.s, toward zero
    CHECK_EQ(c.op(3, fl::one, 0u), fl::max);                 // x / 0
    CHECK((c.fcr() & (f31::D | f31::SD)) == (f31::D | f31::SD));
    CHECK_EQ(c.op(3, fl::minusOne, 0x00000001u), fl::negMax); // denormal divisor reads as zero
    c.fcr() = 0;
    CHECK_EQ(c.op(3, 0u, 0u), fl::max);                      // 0 / 0
    CHECK((c.fcr() & (f31::I | f31::SI)) == (f31::I | f31::SI));
}

TEST_CASE("fpu.sqrt_rsqrt")
{
    Fpu c;
    c.f(2) = fl::four;
    c.exec(fpu(4, 2, 0, 3));                     // sqrt.s $f3, $f2 (reads ft)
    CHECK_EQ(c.f(3), fl::two);
    c.f(2) = 0xC0800000u;                        // -4
    c.exec(fpu(4, 2, 0, 3));
    CHECK_EQ(c.f(3), fl::two);
    CHECK((c.fcr() & (f31::I | f31::SI)) == (f31::I | f31::SI));
    c.f(2) = fl::four;
    c.exec(fpu(4, 2, 0, 3));
    CHECK_EQ(c.fcr() & f31::I, 0u);              // cleared by the next sqrt
    CHECK_EQ(c.op(22, fl::one, fl::four), fl::half);         // rsqrt.s
    CHECK_EQ(c.op(22, fl::minusOne, 0u), fl::negMax);        // rsqrt by zero: sign of fs
    CHECK((c.fcr() & f31::D) != 0);
}

TEST_CASE("fpu.accumulator_forms")
{
    Fpu c;
    c.f(1) = fl::two;
    c.f(2) = fl::three;
    c.exec(fpu(24, 2, 1, 0)); CHECK_EQ(c.acc(), 0x40A00000u);  // adda.s: 5
    c.exec(fpu(25, 2, 1, 0)); CHECK_EQ(c.acc(), fl::minusOne); // suba.s: -1
    c.exec(fpu(26, 2, 1, 0)); CHECK_EQ(c.acc(), fl::six);      // mula.s: 6
    c.exec(fpu(30, 2, 1, 0)); CHECK_EQ(c.acc(), 0x41400000u);  // madda.s: 6 + 6 = 12
    c.exec(fpu(31, 2, 1, 0)); CHECK_EQ(c.acc(), fl::six);      // msuba.s: 12 - 6
    c.acc() = fl::one;
    CHECK_EQ(c.op(28, fl::two, fl::three), fl::seven);         // madd.s: 1 + 6
    CHECK_EQ(c.op(29, fl::two, fl::three), 0xC0A00000u);       // msub.s: 1 - 6
}

TEST_CASE("fpu.unary_minmax_and_conversions")
{
    Fpu c;
    c.fcr() = f31::O | f31::U;
    CHECK_EQ(c.op(5, fl::minusOne, 0), fl::one);             // abs.s clears O/U
    CHECK_EQ(c.fcr() & (f31::O | f31::U), 0u);
    CHECK_EQ(c.op(7, fl::one, 0), fl::minusOne);             // neg.s
    CHECK_EQ(c.op(40, fl::minusOne, fl::one), fl::one);      // max.s
    CHECK_EQ(c.op(40, 0x80000000u, 0u), 0u);                 // -0 < +0
    CHECK_EQ(c.op(41, fl::minusOne, 0xC0000000u), 0xC0000000u); // min.s
    CHECK_EQ(c.op(40, 0x7F800000u, fl::one), 0x7F800000u);   // exponent 255 is just large
    CHECK_EQ(c.op(36, 0xC0300000u, 0), 0xFFFFFFFEu);         // cvt.w.s -2.75 -> -2
    CHECK_EQ(c.op(36, 0x4F000000u, 0), 0x7FFFFFFFu);         // saturates
    c.f(1) = 16777219u;
    c.exec(cop(1, 20, 0, 1, (3u << 6) | 32u));               // cvt.s.w
    CHECK_EQ(c.f(3), 0x4B800001u);
}

TEST_CASE("fpu.compare_and_branch")
{
    Fpu c;
    c.f(1) = fl::one;
    c.f(2) = fl::two;
    c.exec(fpu(52, 2, 1, 0));                    // c.lt.s 1 < 2
    CHECK((c.fcr() & f31::C) != 0);
    c.exec(fpu(50, 2, 1, 0));                    // c.eq.s
    CHECK((c.fcr() & f31::C) == 0);
    c.exec(fpu(54, 1, 1, 0));                    // c.le.s 1 <= 1
    CHECK((c.fcr() & f31::C) != 0);
    c.exec(fpu(48, 2, 1, 0));                    // c.f.s
    CHECK((c.fcr() & f31::C) == 0);
    c.f(4) = 0x00000001u;                        // denormal == +0
    c.f(5) = 0x80000000u;
    c.exec(fpu(50, 5, 4, 0));
    CHECK((c.fcr() & f31::C) != 0);

    for (const u32 sub : {0u, 1u, 2u, 3u}) {     // bc1f, bc1t, bc1fl, bc1tl with C set
        Fpu b;
        b.fcr() = f31::C;
        b.program({cop(1, 8, sub, 0, 4), kNop});
        b.step();
        const bool taken = b.s().inDelaySlot == 1 && b.s().nextPc == kBase + 20;
        CHECK_EQ(taken, (sub & 1u) != 0);
    }
}
