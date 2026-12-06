// EEState tests: lane accessors, layout pinning, reset values, hardwired registers, diffing.
#include "support/test_framework.hpp"

#include "p3fes/ee/ee_state.hpp"

#include <cstring>
#include <memory>

using namespace p3fes::ee;

namespace {

GuestGpr pattern()
{
    GuestGpr g;
    g.ud[0] = 0x0706050403020100ull;
    g.ud[1] = 0x0F0E0D0C0B0A0908ull;
    return g;
}

} // namespace

TEST_CASE("ee_state.gpr_lanes_read_little_endian")
{
    const GuestGpr g = pattern();
    for (unsigned i = 0; i < 16; ++i) {
        CHECK_EQ(g.u8(i), static_cast<std::uint8_t>(i));
    }
    CHECK_EQ(g.u16(0), 0x0100u);
    CHECK_EQ(g.u16(7), 0x0F0Eu);
    CHECK_EQ(g.u32(0), 0x03020100u);
    CHECK_EQ(g.u32(1), 0x07060504u);
    CHECK_EQ(g.u32(2), 0x0B0A0908u);
    CHECK_EQ(g.u32(3), 0x0F0E0D0Cu);
    CHECK_EQ(g.u64(1), 0x0F0E0D0C0B0A0908ull);

    // In-memory order equals guest memory order (what lq/sq and the JIT rely on).
    std::uint8_t bytes[16];
    std::memcpy(bytes, &g, sizeof bytes);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK_EQ(bytes[i], static_cast<std::uint8_t>(i));
    }
}

TEST_CASE("ee_state.gpr_lane_writes_touch_only_their_lane")
{
    GuestGpr g = pattern();
    g.setU32(2, 0xDEADBEEFu);
    CHECK_EQ(g.ud[0], 0x0706050403020100ull);
    CHECK_EQ(g.ud[1], 0x0F0E0D0CDEADBEEFull);
    g.setU16(1, 0xAAAAu);
    CHECK_EQ(g.ud[0], 0x07060504AAAA0100ull);
    g.setU8(15, 0x55u);
    CHECK_EQ(g.ud[1], 0x550E0D0CDEADBEEFull);
    g.setU64(0, 1);
    CHECK_EQ(g.ud[0], 1ull);
    CHECK_EQ(g.ud[1], 0x550E0D0CDEADBEEFull);
}

TEST_CASE("ee_state.signed_views")
{
    GuestGpr g;
    g.ud[0] = 0xFFFFFFFF80000000ull;
    CHECK_EQ(g.s32(0), static_cast<std::int32_t>(0x80000000u));
    CHECK_EQ(g.s32(1), -1);
    CHECK_EQ(g.s64(0), static_cast<std::int64_t>(0xFFFFFFFF80000000ull));
}

TEST_CASE("ee_state.sext32_keeps_upper_doubleword")
{
    GuestGpr g = pattern();
    g.setSext32(0x80000001u);
    CHECK_EQ(g.ud[0], 0xFFFFFFFF80000001ull);
    CHECK_EQ(g.ud[1], 0x0F0E0D0C0B0A0908ull);
    g.setSext32(0x7FFFFFFFu);
    CHECK_EQ(g.ud[0], 0x000000007FFFFFFFull);
}

TEST_CASE("ee_state.lane_index_is_masked")
{
    // Out-of-range lane numbers wrap instead of reading outside the register.
    const GuestGpr g = pattern();
    CHECK_EQ(g.u32(4), g.u32(0));
    CHECK_EQ(g.u8(16), g.u8(0));
}

TEST_CASE("ee_state.layout_offsets")
{
    CHECK_EQ(EEStateLayout::gpr, 0u);
    CHECK_EQ(EEStateLayout::gpr + 31 * sizeof(GuestGpr), 496u);  // $ra
    CHECK_EQ(EEStateLayout::hi, 512u);
    CHECK_EQ(EEStateLayout::lo, 528u);
    CHECK_EQ(EEStateLayout::fpr % 4, 0u);
    CHECK_EQ(EEStateLayout::vf % 16, 0u);
    CHECK_EQ(alignof(EEState), 16u);
    CHECK_EQ(sizeof(EEState), EEStateLayout::size);
    CHECK_EQ(kEEStateLayoutVersion, 1u);
}

TEST_CASE("ee_state.hi_lo_pipeline_views")
{
    EEState s{};
    s.hi.ud[0] = 1;
    s.hi.ud[1] = 2;
    s.lo.ud[0] = 3;
    s.lo.ud[1] = 4;
    CHECK_EQ(s.hi0(), 1u);
    CHECK_EQ(s.hi1(), 2u);
    CHECK_EQ(s.lo0(), 3u);
    CHECK_EQ(s.lo1(), 4u);
}

TEST_CASE("ee_state.reset_power_on")
{
    auto s = std::make_unique<EEState>();
    std::memset(s.get(), 0xA5, sizeof(EEState));
    resetPowerOn(*s);

    CHECK_EQ(s->pc, 0xBFC00000u);
    CHECK_EQ(s->nextPc, 0xBFC00004u);
    CHECK_EQ(s->inDelaySlot, 0u);
    for (unsigned i = 0; i < 32; ++i) {
        CHECK(s->gpr[i] == GuestGpr{});
    }
    CHECK(s->hi == GuestGpr{});
    CHECK(s->lo == GuestGpr{});
    CHECK_EQ(s->sa, 0u);
    CHECK_EQ(s->cop0[Cop0Reg::PRId], kPRIdValue);
    CHECK_EQ(s->cop0[Cop0Reg::Status], kStatusReset);
    CHECK((s->cop0[Cop0Reg::Status] & status::ERL) != 0);
    CHECK((s->cop0[Cop0Reg::Status] & status::BEV) != 0);
    CHECK_EQ(s->cop0[Cop0Reg::Random], 47u);
    CHECK_EQ(s->fpu.fcr0, kFcr0Value);
    CHECK_EQ(s->fpu.fcr31, kFcr31Reset);
    CHECK_EQ(s->vu0.vf[0].w(), kFloatOne);
    CHECK_EQ(s->vu0.vf[0].x(), 0u);
    CHECK_EQ(s->vu0.vi(0), 0u);
    CHECK_EQ(s->vu0[Vu0Ctrl::R], kFloatOne);
    CHECK_EQ(s->retired, 0u);

    resetPowerOn(*s, 0x00100008u);
    CHECK_EQ(s->pc, 0x00100008u);
    CHECK_EQ(s->nextPc, 0x0010000Cu);
}

TEST_CASE("ee_state.enforce_hardwired")
{
    EEState s{};
    resetPowerOn(s);
    s.gpr[0].ud[0] = 5;
    s.gpr[0].ud[1] = 6;
    s.vu0.vf[0].f[1] = 0x40000000u;
    s.vu0.ccr[0] = 7;
    s.gpr[1].ud[0] = 9;
    s.enforceHardwired();
    CHECK(s.gpr[0] == GuestGpr{});
    CHECK_EQ(s.vu0.vf[0].y(), 0u);
    CHECK_EQ(s.vu0.vf[0].w(), kFloatOne);
    CHECK_EQ(s.vu0.ccr[0], 0u);
    CHECK_EQ(s.gpr[1].ud[0], 9u);  // only hardwired registers are touched
}

TEST_CASE("ee_state.float_bits_roundtrip")
{
    CHECK_EQ(floatToBits(1.0f), kFloatOne);
    CHECK_EQ(bitsToFloat(0xC0000000u), -2.0f);
    // A PS2 "max" value (exponent 255) is a normal number on the EE; stored bits must survive.
    EEState s{};
    s.fpu.fpr[3] = 0x7FFFFFFFu;
    EEState copy = s;
    CHECK_EQ(copy.fpu.fpr[3], 0x7FFFFFFFu);
}

TEST_CASE("ee_state.diff_equal_states_is_empty")
{
    EEState a{};
    resetPowerOn(a, 0x00100000u);
    EEState b = a;
    CHECK(a == b);
    CHECK(diffStates(a, b).empty());
}

TEST_CASE("ee_state.diff_reports_each_field")
{
    EEState a{};
    resetPowerOn(a, 0x00100000u);
    EEState b = a;
    b.gpr[4].ud[1] = 0x1234;            // a0 upper half
    b.lo.ud[1] = 1;                     // LO1
    b.fpu.fcr31 ^= fcr31::C;
    b.cop0[Cop0Reg::Cause] = cause::BD;
    b.cop0.tlb[47].entryHi = 0xFFu;
    b.vu0.vf[5].f[2] = 0x3F800000u;     // vf5.z
    b.vu0[Vu0Ctrl::Q] = 0x40000000u;
    b.pc += 4;

    CHECK(!(a == b));
    const auto diffs = diffStates(a, b);
    CHECK_EQ(diffs.size(), 8u);

    auto has = [&](const char* field, std::uint64_t expected, std::uint64_t actual) {
        for (const auto& d : diffs) {
            if (d.field == field) {
                return d.expected == expected && d.actual == actual;
            }
        }
        return false;
    };
    CHECK(has("gpr[4] (a0).ud[1]", 0, 0x1234));
    CHECK(has("lo.ud[1]", 0, 1));
    CHECK(has("fpu.fcr31", kFcr31Reset, kFcr31Reset ^ fcr31::C));
    CHECK(has("cop0.Cause", 0, cause::BD));
    CHECK(has("cop0.tlb[47].entryHi", 0, 0xFF));
    CHECK(has("vu0.vf[5].z", 0, 0x3F800000u));
    CHECK(has("vu0.Q", 0, 0x40000000u));
    CHECK(has("pc", 0x00100000u, 0x00100004u));
}

TEST_CASE("ee_state.register_names")
{
    CHECK(gprName(0) == "zero");
    CHECK(gprName(29) == "sp");
    CHECK(gprName(31) == "ra");
    CHECK(cop0Name(12) == "Status");
    CHECK(cop0Name(7) == "cop0_7");
    CHECK(cop0Name(30) == "ErrorEPC");
    CHECK(vu0CtrlName(3) == "vi3");
    CHECK(vu0CtrlName(22) == "Q");
    CHECK(vu0CtrlName(31) == "CMSAR1");
}

TEST_CASE("ee_state.format_mentions_key_registers")
{
    EEState s{};
    resetPowerOn(s, 0x00100000u);
    s.gpr[29].ud[0] = 0x01FFFF00u;
    const std::string text = formatState(s);
    CHECK(text.find("pc=00100000") != std::string::npos);
    CHECK(text.find("sp  =0000000000000000_0000000001ffff00") != std::string::npos);
    CHECK(text.find("Status=70400004") != std::string::npos);
    CHECK(text.find("vf0 =00000000 00000000 00000000 3f800000") != std::string::npos);
}
