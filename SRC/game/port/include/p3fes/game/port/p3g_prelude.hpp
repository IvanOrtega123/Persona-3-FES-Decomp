// First include of every converted unit (tools/game-port/port_units.py): the host headers the
// converted C uses, outside the game namespace, and what the converted text expects to find.
#pragma once

#include "p3fes/game/port/p3g.hpp"

#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

#ifdef _MSC_VER
#pragma warning(disable : 4005 4018 4100 4101 4102 4146 4189 4244 4245 4267 4305 4309 4389 4456 4457 4458 4459 4505 4554 4701 4702 4706 4715 4716 4838 5208)
#endif

// The PS2 alignment of a structure or member (GCC's aligned attribute in the upstream source).
#define P3G_ALIGNAS(n) alignas(n)

// C's null pointer constant, as converted code compares and assigns guest pointers with it.
#undef NULL
#define NULL nullptr

namespace p3g {

// Type-ids the converter writes where C's declarator syntax would be needed.
template <typename T>
using ptr = T*;
namespace detail {
template <typename T, std::size_t N>
struct arr_of { using type = T[N]; };
template <typename T>
struct arr_of<T, 0> { using type = T[]; }; // `extern T x[];` and trailing `T x[0];`
} // namespace detail
template <typename T, std::size_t N>
using arr = typename detail::arr_of<T, N>::type;

// The EE's 128-bit integer (u_long128): only moved around by game code. Not over-aligned here:
// the converter puts the PS2's 16-byte alignment on the records that need it (record_alignment).
struct u128 {
    std::uint32_t w[4];
};

} // namespace p3g

namespace p3g::game {

// C lets enums step like integers (`for (port = 0; port < MAX; port++)`).
template <typename E>
    requires std::is_enum_v<E>
constexpr E& operator++(E& e) noexcept
{
    return e = static_cast<E>(static_cast<std::underlying_type_t<E>>(e) + 1);
}
template <typename E>
    requires std::is_enum_v<E>
constexpr E& operator--(E& e) noexcept
{
    return e = static_cast<E>(static_cast<std::underlying_type_t<E>>(e) - 1);
}
template <typename E>
    requires std::is_enum_v<E>
constexpr E operator++(E& e, int) noexcept
{
    E o = e;
    ++e;
    return o;
}
template <typename E>
    requires std::is_enum_v<E>
constexpr E operator--(E& e, int) noexcept
{
    E o = e;
    --e;
    return o;
}


// The PS2 C types (32-bit size_t, as the game's structures have them).
using size_t = std::uint32_t;
using ptrdiff_t = std::int32_t;
using intptr_t = std::int32_t;
using uintptr_t = std::uint32_t;

// Host C library functions the converted code calls with guest pointers (gptr) among their
// variadic arguments: a gptr passes as the host pointer.
namespace detail {
template <typename T>
decltype(auto) hostArg(const T& v)
{
    if constexpr (requires { v.addr; } && std::is_convertible_v<T, const void*>) return static_cast<const void*>(v);
    else if constexpr (requires { v.addr; }) return static_cast<const char*>(static_cast<const void*>(::p3g::hostOf(v.addr)));
    else return (v);
}
} // namespace detail

template <typename... A>
int sprintf(char* out, const char* fmt, const A&... a)
{
    return std::sprintf(out, fmt, detail::hostArg(a)...);
}

template <typename... A>
int snprintf(char* out, std::size_t n, const char* fmt, const A&... a)
{
    return std::snprintf(out, n, fmt, detail::hostArg(a)...);
}

} // namespace p3g::game
