// Single-precision arithmetic as the EE FPU (COP1) and the VUs compute it.
//
// The PS2 floating-point units are not IEEE 754 machines. The rules implemented here, and how sure
// we are of each, are listed in docs/interpreter.md ("Floating point"). In short:
//
//   * Operands are raw bit patterns. Exponent 0 (zero and every denormal) reads as a signed zero.
//     Exponent 255 is NOT Inf/NaN: it is an ordinary number (1.m * 2^128).
//   * Results are rounded toward zero to 24 significant bits.
//   * A result too large for exponent 255 clamps to +/-0x7FFFFFFF and reports overflow.
//   * A non-zero result too small for exponent 1 becomes a signed zero and reports underflow.
//
// Everything is computed with host doubles on exactly-converted operands, followed by a
// bit-level truncation, so the host rounding mode and the host's own denormal/NaN handling never
// leak into a result. Each function says where the host computation is exact.
#pragma once

#include <cstdint>

namespace p3fes::interp::ps2f {

inline constexpr std::uint32_t kSignBit = 0x80000000u;
inline constexpr std::uint32_t kMaxMagnitude = 0x7FFFFFFFu; // largest PS2 float: (2 - 2^-23) * 2^128

struct Result {
    std::uint32_t bits = 0;
    bool overflow = false;
    bool underflow = false;
};

// True when the operand reads as zero (exponent field 0: zero or a denormal).
[[nodiscard]] constexpr bool isZero(std::uint32_t bits) noexcept { return (bits & 0x7F800000u) == 0; }
[[nodiscard]] constexpr bool isNegative(std::uint32_t bits) noexcept { return (bits & kSignBit) != 0; }

// Exact value of an operand (denormals read as signed zero, exponent 255 as a finite number).
[[nodiscard]] double toDouble(std::uint32_t bits) noexcept;

// Rounds a host value toward zero to a PS2 float, clamping as described above. Callers must pass
// a value that is already the exact result or a value truncated toward zero from it (truncating
// twice toward zero gives the same result as truncating once).
[[nodiscard]] Result fromDouble(double value) noexcept;

[[nodiscard]] Result add(std::uint32_t a, std::uint32_t b) noexcept;
[[nodiscard]] Result sub(std::uint32_t a, std::uint32_t b) noexcept;
[[nodiscard]] Result mul(std::uint32_t a, std::uint32_t b) noexcept;
// acc + a * b and acc - a * b, with the product rounded and clamped first (two operations, as
// PCSX2 models MADD.S / VMADD). Overflow/underflow of either step is reported.
[[nodiscard]] Result madd(std::uint32_t acc, std::uint32_t a, std::uint32_t b) noexcept;
[[nodiscard]] Result msub(std::uint32_t acc, std::uint32_t a, std::uint32_t b) noexcept;
// a / b for a non-zero divisor (callers handle divide-by-zero, which differs between FPU and VU).
[[nodiscard]] Result div(std::uint32_t a, std::uint32_t b) noexcept;
// sqrt(|t|).
[[nodiscard]] Result sqrtAbs(std::uint32_t t) noexcept;
// s / sqrt(|t|) for a non-zero t. Two host roundings: may differ from hardware in the last bit.
[[nodiscard]] Result rsqrtAbs(std::uint32_t s, std::uint32_t t) noexcept;

// Numeric comparison of the operand values: -1, 0 or 1. +0, -0 and denormals are all equal.
[[nodiscard]] int compare(std::uint32_t a, std::uint32_t b) noexcept;

// Total order used by MAX.S/MIN.S and VMAX/VMINI: sign-magnitude integer order of the raw bits
// (-0 < +0, denormals ordered by their bits). Returns the larger / smaller operand unchanged.
[[nodiscard]] std::uint32_t maxBits(std::uint32_t a, std::uint32_t b) noexcept;
[[nodiscard]] std::uint32_t minBits(std::uint32_t a, std::uint32_t b) noexcept;

// value * 2^fractionBits truncated toward zero, saturating to INT32_MIN/INT32_MAX
// (CVT.W.S with fractionBits = 0, VFTOI0/4/12/15).
[[nodiscard]] std::uint32_t toFixed(std::uint32_t bits, unsigned fractionBits) noexcept;
// int / 2^fractionBits rounded toward zero (CVT.S.W, VITOF0/4/12/15).
[[nodiscard]] std::uint32_t fromFixed(std::uint32_t value, unsigned fractionBits) noexcept;

} // namespace p3fes::interp::ps2f
