// PS2 float core: rounding toward zero, denormals as zero, exponent 255 as a number, clamping.
#include "interp_test_support.hpp"

#include "p3fes/interp/ps2_float.hpp"

using namespace p3fes::interp;
using namespace itest;

TEST_CASE("ps2_float.operands")
{
    CHECK_EQ(ps2f::toDouble(fl::one), 1.0);
    CHECK_EQ(ps2f::toDouble(0x00000001u), 0.0);          // denormal reads as zero
    CHECK(ps2f::isNegative(0x80000001u) && ps2f::isZero(0x80000001u));
    CHECK_EQ(ps2f::toDouble(0x7F800000u), 0x1p128);      // exponent 255 is a number, not Inf
    CHECK_EQ(ps2f::toDouble(0x7FFFFFFFu), 0x1.fffffep128);
}

TEST_CASE("ps2_float.add_rounds_toward_zero")
{
    // 1 + 0.75 ulp: nearest rounding would give 0x3F800001.
    CHECK_EQ(ps2f::add(fl::one, 0x33C00000u).bits, fl::one);
    // 1 - 2^-60: exponents 60 apart (sticky path); the exact result is just below 1.
    CHECK_EQ(ps2f::add(fl::one, 0xA1800000u).bits, 0x3F7FFFFFu);
    CHECK_EQ(ps2f::add(fl::one, 0x21800000u).bits, fl::one);
    CHECK_EQ(ps2f::add(fl::one, fl::two).bits, fl::three);
    CHECK_EQ(ps2f::sub(fl::one, fl::one).bits, 0u);      // exact zero is +0
    CHECK_EQ(ps2f::add(fl::one, 0x00000005u).bits, fl::one); // denormal operand
}

TEST_CASE("ps2_float.overflow_and_underflow")
{
    const auto big = ps2f::mul(0x7F7FFFFFu, fl::four);
    CHECK(big.overflow && !big.underflow);
    CHECK_EQ(big.bits, fl::max);
    CHECK_EQ(ps2f::mul(0xFF7FFFFFu, fl::four).bits, fl::negMax);
    const auto e255 = ps2f::mul(0x7F000000u, fl::two);   // 2^127 * 2 = 2^128: exponent 255, no overflow
    CHECK(!e255.overflow);
    CHECK_EQ(e255.bits, 0x7F800000u);
    const auto tiny = ps2f::mul(0x00800000u, fl::half);  // 2^-127
    CHECK(tiny.underflow && !tiny.overflow);
    CHECK_EQ(tiny.bits, 0u);
    CHECK_EQ(ps2f::mul(0x80800000u, fl::half).bits, 0x80000000u);
}

TEST_CASE("ps2_float.div_sqrt_truncate")
{
    CHECK_EQ(ps2f::div(fl::one, fl::three).bits, 0x3EAAAAAAu);  // nearest: 0x3EAAAAAB
    CHECK_EQ(ps2f::div(fl::two, fl::three).bits, 0x3F2AAAAAu);  // nearest: 0x3F2AAAAB
    CHECK_EQ(ps2f::sqrtAbs(fl::four).bits, fl::two);
    CHECK_EQ(ps2f::sqrtAbs(0xC0800000u).bits, fl::two);
    CHECK_EQ(ps2f::sqrtAbs(fl::two).bits, 0x3FB504F3u);
    CHECK_EQ(ps2f::rsqrtAbs(fl::one, fl::four).bits, fl::half);
}

TEST_CASE("ps2_float.compare_and_order")
{
    CHECK_EQ(ps2f::compare(0x00000001u, 0x80000000u), 0); // denormal == -0 == +0
    CHECK_EQ(ps2f::compare(fl::minusOne, fl::one), -1);
    CHECK_EQ(ps2f::compare(0x7F800000u, 0x7F7FFFFFu), 1);
    CHECK_EQ(ps2f::maxBits(0x80000000u, 0u), 0u);
    CHECK_EQ(ps2f::minBits(0x80000000u, 0u), 0x80000000u);
    CHECK_EQ(ps2f::maxBits(fl::minusOne, 0xC0000000u), fl::minusOne);
}

TEST_CASE("ps2_float.fixed_point")
{
    CHECK_EQ(ps2f::toFixed(0x40300000u, 0), 2u);           // 2.75
    CHECK_EQ(ps2f::toFixed(0xC0300000u, 0), 0xFFFFFFFEu);  // -2.75 -> -2
    CHECK_EQ(ps2f::toFixed(0x4F000000u, 0), 0x7FFFFFFFu);  // 2^31 saturates
    CHECK_EQ(ps2f::toFixed(0xCF000000u, 0), 0x80000000u);
    CHECK_EQ(ps2f::toFixed(0x7F800000u, 0), 0x7FFFFFFFu);
    CHECK_EQ(ps2f::toFixed(0x3FC00000u, 4), 24u);          // 1.5 * 16
    CHECK_EQ(ps2f::fromFixed(16777219u, 0), 0x4B800001u);  // rounds toward zero (nearest: ...02)
    CHECK_EQ(ps2f::fromFixed(24u, 4), 0x3FC00000u);
    CHECK_EQ(ps2f::fromFixed(0xFFFFFFFFu, 0), fl::minusOne);
}
