// Loads/stores (including unaligned partial accesses and 128-bit), memory faults, COP0.
#include "interp_test_support.hpp"

using namespace itest;
using namespace itest::enc;
using p3fes::interp::StopReason;
using p3fes::ee::ExcCode;
using p3fes::ee::Cop0Reg;

namespace {
constexpr u32 kData = 0x00200000u;

void fillPattern(Cpu& c)
{
    for (u32 k = 0; k < 32; ++k) c.mem.store8(kData + k, static_cast<std::uint8_t>(k));
}
} // namespace

TEST_CASE("interp.loads_extend_correctly")
{
    Cpu c;
    fillPattern(c);
    c.mem.store32(kData + 0x20, 0x8000FF80u);
    c.x(1) = kData + 0x20;
    c.exec(i(32, 1, 2, 0)); CHECK_EQ(c.x(2), 0xFFFFFFFFFFFFFF80ull);   // lb
    c.exec(i(36, 1, 2, 0)); CHECK_EQ(c.x(2), 0x80u);                   // lbu
    c.exec(i(33, 1, 2, 2)); CHECK_EQ(c.x(2), 0xFFFFFFFFFFFF8000ull);   // lh
    c.exec(i(37, 1, 2, 2)); CHECK_EQ(c.x(2), 0x8000u);                 // lhu
    c.exec(i(35, 1, 2, 0)); CHECK_EQ(c.x(2), 0xFFFFFFFF8000FF80ull);   // lw
    c.exec(i(39, 1, 2, 0)); CHECK_EQ(c.x(2), 0x8000FF80u);             // lwu
    c.x(1) = kData;
    c.exec(i(55, 1, 2, 8)); CHECK_EQ(c.x(2), 0x0F0E0D0C0B0A0908ull);   // ld
    c.exec(i(30, 1, 3, 0x1B));                                         // lq ignores the low 4 bits
    CHECK_EQ(c.g(3).ud[0], 0x1716151413121110ull);
    CHECK_EQ(c.g(3).ud[1], 0x1F1E1D1C1B1A1918ull);
    c.exec(i(49, 1, 5, 4)); CHECK_EQ(c.s().fpu.fpr[5], 0x07060504u);   // lwc1
}

TEST_CASE("interp.stores")
{
    Cpu c;
    c.x(1) = kData;
    c.x(2) = 0x1122334455667788ull;
    c.exec(i(40, 1, 2, 0)); CHECK_EQ(c.mem.load8(kData), 0x88u);                 // sb
    c.exec(i(41, 1, 2, 2)); CHECK_EQ(c.mem.load16(kData + 2), 0x7788u);          // sh
    c.exec(i(43, 1, 2, 4)); CHECK_EQ(c.mem.load32(kData + 4), 0x55667788u);      // sw
    c.exec(i(63, 1, 2, 8)); CHECK_EQ(c.mem.load64(kData + 8), 0x1122334455667788ull); // sd
    c.g(3).ud[0] = 0xAAAAAAAAAAAAAAAAull;
    c.g(3).ud[1] = 0xBBBBBBBBBBBBBBBBull;
    c.exec(i(31, 1, 3, 0x1F));                                                   // sq at 0x10 (masked)
    CHECK_EQ(c.mem.load64(kData + 0x10), 0xAAAAAAAAAAAAAAAAull);
    CHECK_EQ(c.mem.load64(kData + 0x18), 0xBBBBBBBBBBBBBBBBull);
    c.s().fpu.fpr[7] = 0x3F800000u;
    c.exec(i(57, 1, 7, 0x20)); CHECK_EQ(c.mem.load32(kData + 0x20), 0x3F800000u); // swc1
}

TEST_CASE("interp.unaligned_word_and_doubleword")
{
    Cpu c;
    fillPattern(c);
    c.x(1) = kData + 1;
    c.exec(i(38, 1, 2, 0));                      // lwr 0(a)
    c.exec(i(34, 1, 2, 3));                      // lwl 3(a)
    CHECK_EQ(c.x(2), 0x04030201u);
    c.x(1) = kData + 3;
    c.exec(i(27, 1, 3, 0));                      // ldr 0(a)
    c.exec(i(26, 1, 3, 7));                      // ldl 7(a)
    CHECK_EQ(c.x(3), 0x0A09080706050403ull);
    // A partial lwr keeps bits 63..32 and the untouched top byte.
    c.x(4) = 0xAAAAAAAABBBBBBBBull;
    c.x(1) = kData + 1;
    c.exec(i(38, 1, 4, 0));
    CHECK_EQ(c.x(4), 0xAAAAAAAABB030201ull);
    // A full lwr (offset 0) sign-extends.
    c.mem.store32(kData + 0x40, 0x80000001u);
    c.x(1) = kData + 0x40;
    c.exec(i(38, 1, 4, 0));
    CHECK_EQ(c.x(4), 0xFFFFFFFF80000001ull);

    // Unaligned stores.
    c.x(5) = 0xAABBCCDDu;
    c.x(1) = kData + 0x101;
    c.exec(i(46, 1, 5, 0));                      // swr 0(a)
    c.exec(i(42, 1, 5, 3));                      // swl 3(a)
    CHECK_EQ(c.mem.load8(kData + 0x100), 0u);
    CHECK_EQ(c.mem.load8(kData + 0x101), 0xDDu);
    CHECK_EQ(c.mem.load8(kData + 0x104), 0xAAu);
    CHECK_EQ(c.mem.load8(kData + 0x105), 0u);
    c.x(6) = 0x1122334455667788ull;
    c.x(1) = kData + 0x203;
    c.exec(i(45, 1, 6, 0));                      // sdr 0(a)
    c.exec(i(44, 1, 6, 7));                      // sdl 7(a)
    CHECK_EQ(c.mem.load8(kData + 0x202), 0u);
    CHECK_EQ(c.mem.load8(kData + 0x203), 0x88u);
    CHECK_EQ(c.mem.load8(kData + 0x20A), 0x11u);
    CHECK_EQ(c.mem.load8(kData + 0x20B), 0u);
    CHECK_EQ(c.mem.load32(kData + 0x204), 0x44556677u);
}

TEST_CASE("interp.memory_faults_are_precise")
{
    Cpu c;
    c.x(1) = kData + 2;
    c.x(2) = 0x99;
    auto res = c.stop(i(35, 1, 2, 0));           // lw misaligned
    CHECK(res.exception == ExcCode::AdEL);
    CHECK_EQ(res.badVAddr, kData + 2);
    CHECK_EQ(c.x(2), 0x99u);
    res = c.stop(i(43, 1, 2, 0));                // sw misaligned
    CHECK(res.exception == ExcCode::AdES);
    c.x(1) = 0x40000000u;                        // not mapped by the fixed memory model
    CHECK(c.stop(i(35, 1, 2, 0)).exception == ExcCode::TLBL);
    CHECK(c.stop(i(43, 1, 2, 0)).exception == ExcCode::TLBS);
    CHECK(c.stop(i(42, 1, 2, 0)).exception == ExcCode::TLBS); // swl reads before it writes
    CHECK_EQ(c.x(2), 0x99u);
    c.exec(i(51, 1, 0, 0));                      // pref: no fault, no effect
    c.exec(i(47, 1, 0, 0));                      // cache: no caches modelled
}

TEST_CASE("interp.cop0_moves")
{
    Cpu c;
    c.x(1) = 0x80001234u;
    c.exec(cop(0, 4, 1, static_cast<u32>(Cop0Reg::EPC)));        // mtc0 EPC
    c.exec(cop(0, 0, 2, static_cast<u32>(Cop0Reg::EPC)));        // mfc0 (sign-extended)
    CHECK_EQ(c.x(2), 0xFFFFFFFF80001234ull);
    const u32 prid = c.s().cop0[Cop0Reg::PRId];
    c.exec(cop(0, 4, 1, static_cast<u32>(Cop0Reg::PRId)));       // read-only
    CHECK_EQ(c.s().cop0[Cop0Reg::PRId], prid);
    c.s().cop0[Cop0Reg::Cause] = p3fes::ee::cause::IP7;
    c.exec(cop(0, 4, 1, static_cast<u32>(Cop0Reg::Compare)));    // acknowledges the timer
    CHECK_EQ(c.s().cop0[Cop0Reg::Cause] & p3fes::ee::cause::IP7, 0u);
    c.x(3) = 0x55;
    c.exec(cop(0, 4, 3, 25, 3));                                  // mtpc pcr1
    CHECK_EQ(c.s().cop0.pcr1, 0x55u);
    c.exec(cop(0, 0, 4, 25, 3));                                  // mfpc pcr1
    CHECK_EQ(c.x(4), 0x55u);
    c.exec(cop(0, 4, 3, 24, 2));                                  // mtiab
    CHECK_EQ(c.s().cop0.iab, 0x55u);
}

TEST_CASE("interp.cop0_tlb_registers")
{
    Cpu c;
    auto& r = c.s().cop0;
    r[Cop0Reg::Index] = 5;
    r[Cop0Reg::PageMask] = 0;
    r[Cop0Reg::EntryHi] = 0x70000000u;
    r[Cop0Reg::EntryLo0] = 0x80000007u;
    r[Cop0Reg::EntryLo1] = 0x00000007u;
    c.exec(cop0co(2));                           // tlbwi
    CHECK_EQ(r.tlb[5].entryHi, 0x70000000u);
    r[Cop0Reg::Random] = 6;
    c.exec(cop0co(6));                           // tlbwr
    CHECK_EQ(r.tlb[6].entryLo0, 0x80000007u);
    r[Cop0Reg::EntryHi] = 0;
    c.exec(cop0co(1));                           // tlbr (Index 5)
    CHECK_EQ(r[Cop0Reg::EntryHi], 0x70000000u);
    c.exec(cop0co(8));                           // tlbp: entry 5 matches first
    CHECK_EQ(r[Cop0Reg::Index], 5u);
    r[Cop0Reg::EntryHi] = 0x12340000u;
    c.exec(cop0co(8));
    CHECK_EQ(r[Cop0Reg::Index], 0x80000000u);    // probe failure
}

TEST_CASE("interp.cop0_branches_need_cpcond0")
{
    Cpu c;
    c.program({cop(0, 8, 1, 0, 4)});             // bc0t +4
    CHECK(c.interp.step().reason == StopReason::Unimplemented);
    bool cond = true;
    c.interp.environment().cpcond0 = [&cond] { return cond; };
    for (const u32 sub : {0u, 1u, 2u, 3u}) {     // bc0f, bc0t, bc0fl, bc0tl
        c.program({cop(0, 8, sub, 0, 4), kNop});
        c.step();
        const bool taken = c.s().inDelaySlot == 1 && c.s().nextPc == kBase + 20;
        CHECK_EQ(taken, (sub & 1u) != 0);
    }
}

TEST_CASE("interp.coprocessor_usability")
{
    using namespace p3fes::ee;
    Cpu c;
    c.s().cop0[Cop0Reg::Status] = status::CU2 | (2u << status::KSU_SHIFT); // user mode, CU0/CU1 clear
    auto res = c.stop(cop(0, 0, 2, 12));         // mfc0
    CHECK(res.exception == ExcCode::CpU);
    res = c.stop(cop(1, 0, 2, 0));               // mfc1
    CHECK(res.exception == ExcCode::CpU);
    c.interp.options().deliverExceptions = true;
    c.stop(cop(1, 0, 2, 0));
    CHECK_EQ((c.s().cop0[Cop0Reg::Cause] & cause::CE_MASK) >> cause::CE_SHIFT, 1u);
}
