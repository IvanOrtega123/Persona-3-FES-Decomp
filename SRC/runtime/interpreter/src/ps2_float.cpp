// PS2 single-precision arithmetic. See the header and docs/interpreter.md for the rules.
#include "p3fes/interp/ps2_float.hpp"

#include <bit>
#include <cmath>
#include <cstdlib>

namespace p3fes::interp::ps2f {
namespace {

// Unbiased exponent of a non-zero operand.
int exponentOf(std::uint32_t bits) noexcept { return static_cast<int>((bits >> 23) & 0xFFu) - 127; }

std::int64_t orderKey(std::uint32_t bits) noexcept
{
    const auto magnitude = static_cast<std::int64_t>(bits & kMaxMagnitude);
    return isNegative(bits) ? -magnitude - 1 : magnitude;
}

} // namespace

double toDouble(std::uint32_t bits) noexcept
{
    const bool negative = isNegative(bits);
    if (isZero(bits)) {
        return negative ? -0.0 : 0.0;
    }
    const auto mantissa = static_cast<double>((bits & 0x007FFFFFu) | 0x00800000u);
    const double magnitude = std::ldexp(mantissa, exponentOf(bits) - 23);
    return negative ? -magnitude : magnitude;
}

Result fromDouble(double value) noexcept
{
    const auto raw = std::bit_cast<std::uint64_t>(value);
    const std::uint32_t sign = (raw >> 63) != 0 ? kSignBit : 0u;
    if (value == 0.0) {
        return {sign, false, false};
    }
    // Every value reaching here is a normal double: PS2 operands span 2^-126..2^129, and products,
    // quotients and square roots of them stay far inside the double range.
    const int exponent = static_cast<int>((raw >> 52) & 0x7FFu) - 1023;
    const int biased = exponent + 127;
    if (biased >= 256) {
        return {sign | kMaxMagnitude, true, false};
    }
    if (biased <= 0) {
        return {sign, false, true};
    }
    const auto mantissa = static_cast<std::uint32_t>((raw & 0x000FFFFFFFFFFFFFull) >> 29); // truncate
    return {sign | (static_cast<std::uint32_t>(biased) << 23) | mantissa, false, false};
}

Result add(std::uint32_t a, std::uint32_t b) noexcept
{
    double x = toDouble(a);
    double y = toDouble(b);
    if (!isZero(a) && !isZero(b)) {
        // The double sum is exact while the exponents are within 29 of each other. Beyond that the
        // smaller operand lies entirely below the result's last kept bit; replacing it by a tiny
        // value of the same sign 40 binades under the larger one keeps the sum exact and lands in
        // the same truncation interval, so the rounded result is unchanged.
        const int ea = exponentOf(a);
        const int eb = exponentOf(b);
        if (ea - eb > 29) {
            y = std::copysign(std::ldexp(1.0, ea - 40), y);
        } else if (eb - ea > 29) {
            x = std::copysign(std::ldexp(1.0, eb - 40), x);
        }
    }
    return fromDouble(x + y);
}

Result sub(std::uint32_t a, std::uint32_t b) noexcept { return add(a, b ^ kSignBit); }

Result mul(std::uint32_t a, std::uint32_t b) noexcept
{
    // 24 x 24 bit significands: the double product is exact.
    return fromDouble(toDouble(a) * toDouble(b));
}

Result madd(std::uint32_t acc, std::uint32_t a, std::uint32_t b) noexcept
{
    const Result product = mul(a, b);
    Result sum = add(acc, product.bits);
    sum.overflow = sum.overflow || product.overflow;
    sum.underflow = sum.underflow || product.underflow;
    return sum;
}

Result msub(std::uint32_t acc, std::uint32_t a, std::uint32_t b) noexcept
{
    const Result product = mul(a, b);
    Result diff = sub(acc, product.bits);
    diff.overflow = diff.overflow || product.overflow;
    diff.underflow = diff.underflow || product.underflow;
    return diff;
}

Result div(std::uint32_t a, std::uint32_t b) noexcept
{
    // A quotient of 24-bit significands is either exactly representable or at least ~2^-48
    // (relative) away from every 24-bit value, so rounding it to 53 bits first cannot move it
    // across a 24-bit truncation boundary.
    return fromDouble(toDouble(a) / toDouble(b));
}

Result sqrtAbs(std::uint32_t t) noexcept
{
    // Same argument as div(): sqrt is correctly rounded on the host and the exact root of a 24-bit
    // value is never within 2^-53 of a 24-bit value it is not equal to.
    return fromDouble(std::sqrt(std::fabs(toDouble(t))));
}

Result rsqrtAbs(std::uint32_t s, std::uint32_t t) noexcept
{
    return fromDouble(toDouble(s) / std::sqrt(std::fabs(toDouble(t))));
}

int compare(std::uint32_t a, std::uint32_t b) noexcept
{
    const double x = toDouble(a);
    const double y = toDouble(b);
    return x < y ? -1 : (x > y ? 1 : 0);
}

std::uint32_t maxBits(std::uint32_t a, std::uint32_t b) noexcept { return orderKey(a) >= orderKey(b) ? a : b; }
std::uint32_t minBits(std::uint32_t a, std::uint32_t b) noexcept { return orderKey(a) <= orderKey(b) ? a : b; }

std::uint32_t toFixed(std::uint32_t bits, unsigned fractionBits) noexcept
{
    const double scaled = std::ldexp(toDouble(bits), static_cast<int>(fractionBits));
    if (scaled >= 2147483648.0) {
        return 0x7FFFFFFFu;
    }
    if (scaled <= -2147483648.0) {
        return 0x80000000u;
    }
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::trunc(scaled)));
}

std::uint32_t fromFixed(std::uint32_t value, unsigned fractionBits) noexcept
{
    const double exact = std::ldexp(static_cast<double>(static_cast<std::int32_t>(value)), -static_cast<int>(fractionBits));
    return fromDouble(exact).bits;
}

} // namespace p3fes::interp::ps2f
