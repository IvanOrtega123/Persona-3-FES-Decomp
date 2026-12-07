#include "support/test_framework.hpp"

#include "p3fes/vu/vu_micro.hpp"

#include <bit>
#include <cstring>
#include <vector>

using namespace p3fes;
using vu::VuMicro;

namespace {

constexpr std::uint32_t kUpperNop = 0x000002FFu;
constexpr std::uint32_t kLowerNop = 0x8000033Cu;
constexpr std::uint32_t kE = 0x40000000u, kI = 0x80000000u;

constexpr std::uint32_t upper(unsigned op, unsigned dest, unsigned ft, unsigned fs, unsigned fd)
{
    return (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | op;
}
constexpr std::uint32_t lowerI(unsigned op, unsigned dest, unsigned it, unsigned is, std::int32_t imm11)
{
    return (op << 25) | (dest << 21) | (it << 16) | (is << 11) | (static_cast<std::uint32_t>(imm11) & 0x7FFu);
}
constexpr std::uint32_t iaddiu(unsigned it, unsigned is, std::uint32_t imm15)
{
    return (0x08u << 25) | ((imm15 >> 11) << 21) | (it << 16) | (is << 11) | (imm15 & 0x7FFu);
}
constexpr std::uint32_t special2(unsigned sop, unsigned fields)
{
    return 0x80000000u | fields | ((sop >> 2) << 6) | 0x3Cu | (sop & 3u);
}

std::uint32_t f(float v) { return std::bit_cast<std::uint32_t>(v); }

struct Program {
    std::vector<std::uint64_t> pairs;
    void add(std::uint32_t hi, std::uint32_t lo) { pairs.push_back((std::uint64_t{hi} << 32) | lo); }
    void load(VuMicro& vu) const { std::memcpy(vu.micro().data(), pairs.data(), pairs.size() * 8); }
};

void putQuad(VuMicro& vu, unsigned index, float x, float y, float z, float w)
{
    const std::uint32_t v[4] = {f(x), f(y), f(z), f(w)};
    std::memcpy(vu.data().data() + index * 16, v, 16);
}

} // namespace

TEST_CASE("vu micro: FMAC ops, I immediate, loads/stores, a VI loop with a delay slot, E bit")
{
    VuMicro vu;
    putQuad(vu, 0, 1, 2, 3, 4);
    Program p;
    p.add(kUpperNop, iaddiu(1, 0, 3));                                   // 0: vi1 = 3
    p.add(kUpperNop, lowerI(0x00, 0xF, 1, 0, 0));                        // 1: lq vf1, 0(vi0)
    p.add(kI | upper(0x28, 0xF, 1, 1, 2), f(2.0f));                      // 2: add vf2 = vf1 + vf1; I = 2
    p.add(upper(0x1E, 0xC, 0, 1, 3), kLowerNop);                         // 3: muli.xy vf3 = vf1 * I
    p.add(kUpperNop, lowerI(0x01, 0xF, 0, 2, 1));                        // 4: sq vf2, 1(vi0)
    p.add(kUpperNop, (0x09u << 25) | (1u << 16) | (1u << 11) | 1u);      // 5: isubiu vi1 = vi1 - 1
    p.add(kUpperNop, lowerI(0x29, 0, 1, 0, -2));                         // 6: ibne vi1, vi0 -> 5
    p.add(kUpperNop, iaddiu(2, 2, 1));                                   // 7: (delay) vi2 += 1
    p.add(kE | kUpperNop, iaddiu(3, 0, 7));                              // 8: E
    p.add(kUpperNop, iaddiu(4, 0, 9));                                   // 9: last
    p.add(kUpperNop, iaddiu(5, 0, 1));                                   // 10: not run
    p.load(vu);
    vu.run(0);
    CHECK(!vu.unsupported().has_value());
    const auto& r = vu.regs();
    CHECK_EQ(r.vf[2].f[0], f(2.0f));
    CHECK_EQ(r.vf[2].f[3], f(8.0f));
    CHECK_EQ(r.vf[3].f[0], f(2.0f));
    CHECK_EQ(r.vf[3].f[1], f(4.0f));
    CHECK_EQ(r.vf[3].f[2], 0u);
    std::uint32_t stored = 0;
    std::memcpy(&stored, vu.data().data() + 16 + 12, 4);
    CHECK_EQ(stored, f(8.0f));
    CHECK_EQ(r.vi[1], 0u);
    CHECK_EQ(r.vi[2], 3u);
    CHECK_EQ(r.vi[3], 7u);
    CHECK_EQ(r.vi[4], 9u);
    CHECK_EQ(r.vi[5], 0u);
    CHECK_EQ(vu.tpc(), 10u * 8u);
}

TEST_CASE("vu micro: Q is the old value until the DIV latency passes or WAITQ")
{
    VuMicro vu;
    putQuad(vu, 0, 6, 2, 0, 0);
    Program p;
    p.add(kUpperNop, lowerI(0x00, 0xF, 1, 0, 0));                        // lq vf1
    p.add(kUpperNop, special2(0x38, (1u << 23) | (0u << 21) | (1u << 16) | (1u << 11))); // div q = vf1.x / vf1.y
    p.add(upper(0x1C, 0x8, 0, 1, 2), kLowerNop);                         // mulq.x vf2 = vf1 * Q (old Q = 1)
    p.add(kUpperNop, special2(0x3B, 0));                                 // waitq
    p.add(upper(0x1C, 0x8, 0, 1, 3), kLowerNop);                         // mulq.x vf3 = vf1 * 3
    p.add(kE | kUpperNop, kLowerNop);
    p.add(kUpperNop, kLowerNop);
    p.load(vu);
    vu.run(0);
    CHECK_EQ(vu.regs().vf[2].f[0], f(6.0f));
    CHECK_EQ(vu.regs().vf[3].f[0], f(18.0f));
    CHECK_EQ(vu.regs().q, f(3.0f));
}

TEST_CASE("vu micro: MAC flags appear 4 cycles after the FMAC op; XGKICK passes the packet address")
{
    VuMicro vu;
    std::vector<std::uint32_t> kicks;
    vu.setXgkick([&](std::uint32_t a) { kicks.push_back(a); });
    Program p;
    p.add(upper(0x2C, 0x8, 0, 0, 1), iaddiu(2, 0, 0xF));                 // 0: sub.x vf1 = 0 (Z.x); vi2 = 0xF
    p.add(kUpperNop, (0x1Au << 25) | (3u << 16) | (2u << 11));           // 1: fmand vi3 = mac & vi2 (not yet)
    p.add(kUpperNop, iaddiu(5, 0, 5));                                   // 2
    p.add(kUpperNop, kLowerNop);                                         // 3
    p.add(kUpperNop, (0x1Au << 25) | (4u << 16) | (2u << 11));           // 4: fmand vi4 (visible now)
    p.add(kE | kUpperNop, special2(0x6C, 5u << 11));                     // 5: xgkick vi5
    p.add(kUpperNop, kLowerNop);
    p.load(vu);
    vu.run(0);
    CHECK_EQ(vu.regs().vi[3], 0u);
    CHECK_EQ(vu.regs().vi[4], 8u);
    CHECK_EQ(kicks.size(), 1u);
    CHECK_EQ(kicks[0], 80u);
}
