// Integer ALU, shifts, HI/LO, SA, branches/jumps/delay slots, traps and exceptions.
#include "interp_test_support.hpp"

using namespace itest;
using namespace itest::enc;
using p3fes::interp::StopReason;
using p3fes::ee::ExcCode;

TEST_CASE("interp.alu_32bit_sign_extends_and_keeps_upper_64")
{
    Cpu c;
    c.g(3).ud[1] = 0x1111222233334444ull;
    c.x(1) = 0x7FFFFFFF;
    c.x(2) = 1;
    c.exec(r(0x21, 1, 2, 3));                    // addu: wraps to INT_MIN, sign-extended
    CHECK_EQ(c.x(3), 0xFFFFFFFF80000000ull);
    CHECK_EQ(c.g(3).ud[1], 0x1111222233334444ull); // bits 127..64 unchanged
    c.exec(r(0x23, 2, 1, 4));                    // subu: 1 - 0x7FFFFFFF
    CHECK_EQ(c.x(4), 0xFFFFFFFF80000002ull);
    c.exec(i(9, 0, 5, 0xFFFF));                  // addiu $5, $0, -1
    CHECK_EQ(c.x(5), ~0ull);
    c.exec(i(8, 2, 6, 0x0010));                  // addi
    CHECK_EQ(c.x(6), 17u);
    c.exec(r(0x20, 2, 2, 7));                    // add
    CHECK_EQ(c.x(7), 2u);
    c.exec(r(0x22, 2, 6, 8));                    // sub: 1 - 17
    CHECK_EQ(c.x(8), static_cast<u64>(-16));
    c.exec(i(15, 0, 9, 0x8001));                 // lui: sign-extended
    CHECK_EQ(c.x(9), 0xFFFFFFFF80010000ull);
}

TEST_CASE("interp.alu_overflow_traps_without_writing")
{
    Cpu c;
    c.x(1) = 0x7FFFFFFF;
    c.x(2) = 1;
    c.x(3) = 0x55;
    auto res = c.stop(r(0x20, 1, 2, 3));        // add overflows
    CHECK(res.reason == StopReason::Exception && res.exception == ExcCode::Ov);
    CHECK_EQ(c.x(3), 0x55u);
    CHECK_EQ(c.s().pc, kBase);                  // precise: pc still at the faulting instruction
    CHECK_EQ(c.s().retired, 0u);
    CHECK(c.stop(i(8, 1, 3, 1)).exception == ExcCode::Ov);   // addi
    c.x(4) = 0xFFFFFFFF80000000ull;
    CHECK(c.stop(r(0x22, 4, 2, 3)).exception == ExcCode::Ov); // sub INT_MIN - 1
    c.x(5) = 0x7FFFFFFFFFFFFFFFull;
    CHECK(c.stop(r(0x2C, 5, 2, 3)).exception == ExcCode::Ov); // dadd
    CHECK(c.stop(i(24, 5, 3, 1)).exception == ExcCode::Ov);   // daddi
    c.x(6) = 0x8000000000000000ull;
    CHECK(c.stop(r(0x2E, 6, 2, 3)).exception == ExcCode::Ov); // dsub
    CHECK_EQ(c.x(3), 0x55u);
    // Non-overflowing 64-bit forms.
    c.exec(r(0x2C, 2, 2, 7));
    CHECK_EQ(c.x(7), 2u);
    c.exec(i(24, 2, 8, 0xFFFE));
    CHECK_EQ(c.x(8), ~0ull);
    c.exec(r(0x2E, 2, 5, 9));
    CHECK_EQ(c.x(9), 0x8000000000000002ull);
}

TEST_CASE("interp.alu_64bit_and_logic")
{
    Cpu c;
    c.x(1) = 0xFFFFFFFFFFFFFFFFull;
    c.x(2) = 2;
    c.exec(r(0x2D, 1, 2, 3)); CHECK_EQ(c.x(3), 1u);                     // daddu
    c.exec(i(25, 2, 4, 0x8000)); CHECK_EQ(c.x(4), 0xFFFFFFFFFFFF8002ull); // daddiu
    c.exec(r(0x2F, 2, 1, 5)); CHECK_EQ(c.x(5), 3u);                     // dsubu
    c.x(6) = 0xF0F0F0F0F0F0F0F0ull;
    c.x(7) = 0x00FF00FF00FF00FFull;
    c.exec(r(0x24, 6, 7, 8)); CHECK_EQ(c.x(8), 0x00F000F000F000F0ull);  // and
    c.exec(r(0x25, 6, 7, 8)); CHECK_EQ(c.x(8), 0xF0FFF0FFF0FFF0FFull);  // or
    c.exec(r(0x26, 6, 7, 8)); CHECK_EQ(c.x(8), 0xF00FF00FF00FF00Full);  // xor
    c.exec(r(0x27, 6, 7, 8)); CHECK_EQ(c.x(8), 0x0F000F000F000F00ull);  // nor
    c.exec(i(12, 6, 9, 0xFFFF)); CHECK_EQ(c.x(9), 0xF0F0u);             // andi: zero-extended
    c.exec(i(13, 6, 9, 0x0F0F)); CHECK_EQ(c.x(9), 0xF0F0F0F0F0F0FFFFull); // ori
    c.exec(i(14, 6, 9, 0xFFFF)); CHECK_EQ(c.x(9), 0xF0F0F0F0F0F00F0Full); // xori
}

TEST_CASE("interp.compare_and_conditional_move")
{
    Cpu c;
    c.x(1) = static_cast<u64>(-5);
    c.x(2) = 3;
    c.exec(r(0x2A, 1, 2, 3)); CHECK_EQ(c.x(3), 1u);   // slt -5 < 3
    c.exec(r(0x2B, 1, 2, 3)); CHECK_EQ(c.x(3), 0u);   // sltu: huge > 3
}

TEST_CASE("interp.compare_immediates")
{
    Cpu c;
    c.x(1) = static_cast<u64>(-5);
    c.exec(i(10, 1, 3, 0xFFFA)); CHECK_EQ(c.x(3), 0u); // slti: -5 < -6 is false
    c.exec(i(10, 1, 3, 0xFFFC)); CHECK_EQ(c.x(3), 1u); // slti: -5 < -4
    c.x(2) = 5;
    c.exec(i(11, 2, 3, 0xFFFF)); CHECK_EQ(c.x(3), 1u); // sltiu: 5 < 0xFFFF...FFFF (sign-extended)
    c.exec(i(11, 1, 3, 0x0001)); CHECK_EQ(c.x(3), 0u);
    c.x(4) = 0x1234;
    c.x(5) = 0;
    c.x(6) = 77;
    c.exec(r(0x0A, 4, 5, 6)); CHECK_EQ(c.x(6), 0x1234u); // movz: rt == 0 -> move
    c.x(6) = 77;
    c.exec(r(0x0B, 4, 5, 6)); CHECK_EQ(c.x(6), 77u);     // movn: rt == 0 -> keep
}

TEST_CASE("interp.shifts")
{
    Cpu c;
    c.x(1) = 0x0000000080000001ull;
    c.exec(r(0x00, 0, 1, 2, 4)); CHECK_EQ(c.x(2), 0x10u);                      // sll
    c.exec(r(0x02, 0, 1, 2, 4)); CHECK_EQ(c.x(2), 0x08000000u);                // srl
    c.exec(r(0x03, 0, 1, 2, 4)); CHECK_EQ(c.x(2), 0xFFFFFFFFF8000000ull);      // sra
    c.x(3) = 36;                                                               // variable shifts use 5 bits
    c.exec(r(0x04, 3, 1, 2)); CHECK_EQ(c.x(2), 0x10u);                         // sllv
    c.exec(r(0x06, 3, 1, 2)); CHECK_EQ(c.x(2), 0x08000000u);                   // srlv
    c.exec(r(0x07, 3, 1, 2)); CHECK_EQ(c.x(2), 0xFFFFFFFFF8000000ull);         // srav
    c.x(4) = 0x8000000000000010ull;
    c.exec(r(0x38, 0, 4, 2, 4)); CHECK_EQ(c.x(2), 0x0000000000000100ull);      // dsll
    c.exec(r(0x3A, 0, 4, 2, 4)); CHECK_EQ(c.x(2), 0x0800000000000001ull);      // dsrl
    c.exec(r(0x3B, 0, 4, 2, 4)); CHECK_EQ(c.x(2), 0xF800000000000001ull);      // dsra
    c.exec(r(0x3C, 0, 4, 2, 4)); CHECK_EQ(c.x(2), 0x0000010000000000ull);      // dsll32
    c.exec(r(0x3E, 0, 4, 2, 4)); CHECK_EQ(c.x(2), 0x0000000008000000ull);      // dsrl32
    c.exec(r(0x3F, 0, 4, 2, 4)); CHECK_EQ(c.x(2), 0xFFFFFFFFF8000000ull);      // dsra32
    c.x(3) = 68;                                                               // 6 bits: 4
    c.exec(r(0x14, 3, 4, 2)); CHECK_EQ(c.x(2), 0x0000000000000100ull);         // dsllv
    c.exec(r(0x16, 3, 4, 2)); CHECK_EQ(c.x(2), 0x0800000000000001ull);         // dsrlv
    c.exec(r(0x17, 3, 4, 2)); CHECK_EQ(c.x(2), 0xF800000000000001ull);         // dsrav
}

TEST_CASE("interp.hi_lo_mult_div")
{
    Cpu c;
    c.x(1) = static_cast<u64>(-3);
    c.x(2) = 0x40000000;
    c.exec(r(0x18, 1, 2, 3));                    // mult rd: -3 * 2^30 = -0xC0000000
    CHECK_EQ(c.s().lo.ud[0], 0x0000000040000000ull);
    CHECK_EQ(c.s().hi.ud[0], 0xFFFFFFFFFFFFFFFFull);
    CHECK_EQ(c.x(3), 0x40000000u);
    c.exec(r(0x19, 1, 2, 3));                    // multu: 0xFFFFFFFD * 2^30
    CHECK_EQ(c.s().lo.ud[0], 0x0000000040000000ull);
    CHECK_EQ(c.s().hi.ud[0], 0x000000003FFFFFFFull);
    c.x(4) = 7;
    c.x(5) = static_cast<u64>(-2);
    c.exec(r(0x1A, 4, 5, 0));                    // div 7 / -2
    CHECK_EQ(c.s().lo.ud[0], static_cast<u64>(-3));
    CHECK_EQ(c.s().hi.ud[0], 1u);
    c.exec(r(0x1B, 4, 5, 0));                    // divu 7 / 0xFFFFFFFE = 0 rem 7
    CHECK_EQ(c.s().lo.ud[0], 0u);
    CHECK_EQ(c.s().hi.ud[0], 7u);
    c.x(6) = 0;
    c.exec(r(0x1A, 4, 6, 0));                    // div by zero (positive): LO = -1, HI = rs
    CHECK_EQ(c.s().lo.ud[0], ~0ull);
    CHECK_EQ(c.s().hi.ud[0], 7u);
    c.exec(r(0x1A, 5, 6, 0));                    // div by zero (negative): LO = 1
    CHECK_EQ(c.s().lo.ud[0], 1u);
    c.exec(r(0x1B, 4, 6, 0));                    // divu by zero
    CHECK_EQ(c.s().lo.ud[0], ~0ull);
    CHECK_EQ(c.s().hi.ud[0], 7u);
    c.x(7) = 0xFFFFFFFF80000000ull;
    c.x(8) = ~0ull;
    c.exec(r(0x1A, 7, 8, 0));                    // INT_MIN / -1
    CHECK_EQ(c.s().lo.ud[0], 0xFFFFFFFF80000000ull);
    CHECK_EQ(c.s().hi.ud[0], 0u);
    c.x(9) = 0x123456789ull;
    c.exec(r(0x11, 9, 0, 0));                    // mthi
    c.exec(r(0x13, 4, 0, 0));                    // mtlo
    c.exec(r(0x10, 0, 0, 10));                   // mfhi
    c.exec(r(0x12, 0, 0, 11));                   // mflo
    CHECK_EQ(c.x(10), 0x123456789ull);
    CHECK_EQ(c.x(11), 7u);
}

TEST_CASE("interp.sa_register")
{
    Cpu c;
    c.x(1) = 0x0000000Bu;
    c.exec(regimm(24, 1, 0x0006));               // mtsab: (0xB ^ 6) & 15 = 13 bytes
    c.exec(r(0x28, 0, 0, 2));                    // mfsa
    CHECK_EQ(c.x(2), 13u);
    c.exec(regimm(25, 1, 0x0001));               // mtsah: ((0xB & 7) ^ 1) * 2 = 4 bytes
    CHECK_EQ(c.s().sa, 4u);
    c.x(3) = 9;
    c.exec(r(0x29, 3, 0, 0));                    // mtsa
    CHECK_EQ(c.s().sa, 9u);
}

TEST_CASE("interp.branch_taken_runs_delay_slot")
{
    Cpu c;
    c.x(1) = 5;
    c.x(2) = 5;
    c.program({i(4, 1, 2, 2), i(9, 0, 3, 1), i(9, 0, 4, 1), i(9, 0, 5, 1)}); // beq +2
    c.step();
    CHECK_EQ(c.s().pc, kBase + 4);
    CHECK_EQ(c.s().nextPc, kBase + 12);
    CHECK_EQ(c.s().inDelaySlot, 1u);
    c.run(2);
    CHECK_EQ(c.x(3), 1u);
    CHECK_EQ(c.x(4), 0u);
    CHECK_EQ(c.x(5), 1u);
    CHECK_EQ(c.s().retired, 3u);
}

TEST_CASE("interp.branch_not_taken_and_likely_annul")
{
    Cpu c;
    c.x(1) = 1;
    c.program({i(4, 1, 0, 2), i(9, 0, 3, 1), i(9, 0, 4, 1)}); // beq not taken: slot runs
    c.run(3);
    CHECK_EQ(c.x(3), 1u);
    CHECK_EQ(c.x(4), 1u);

    Cpu l;
    l.x(1) = 1;
    l.program({i(20, 1, 0, 2), i(9, 0, 3, 1), i(9, 0, 4, 1)}); // beql not taken: slot annulled
    l.run(2);
    CHECK_EQ(l.x(3), 0u);
    CHECK_EQ(l.x(4), 1u);

    Cpu t;
    t.program({i(21, 0, 0, 2), i(9, 0, 3, 1)});               // bnel $0,$0 not taken
    t.step();
    CHECK_EQ(t.s().pc, kBase + 8);
}

TEST_CASE("interp.every_conditional_branch")
{
    struct Case { u32 word; u64 rsValue; bool taken; };
    const Case cases[] = {
        {i(5, 1, 0, 2), 1, true},            // bne
        {i(6, 1, 0, 2), 0, true},            // blez 0
        {i(7, 1, 0, 2), 0, false},           // bgtz 0
        {i(22, 1, 0, 2), static_cast<u64>(-1), true}, // blezl
        {i(23, 1, 0, 2), 1, true},           // bgtzl
        {regimm(0, 1, 2), static_cast<u64>(-1), true}, // bltz
        {regimm(1, 1, 2), 0, true},          // bgez
        {regimm(2, 1, 2), 0, false},         // bltzl (annuls)
        {regimm(3, 1, 2), 3, true},          // bgezl
        {i(20, 1, 1, 2), 9, true},           // beql
        {i(21, 1, 0, 2), 9, true},           // bnel
    };
    for (const Case& k : cases) {
        Cpu c;
        c.x(1) = k.rsValue;
        c.program({k.word, kNop, kNop, kNop});
        c.step();
        CHECK_EQ(c.s().inDelaySlot == 1 && c.s().nextPc == kBase + 12, k.taken);
    }
}

TEST_CASE("interp.jumps_and_links")
{
    Cpu c;
    c.program({j(3, kBase + 0x40), kNop});         // jal
    c.run(2);
    CHECK_EQ(c.s().pc, kBase + 0x40);
    CHECK_EQ(c.x(31), kBase + 8);

    Cpu d;
    d.program({j(2, kBase + 0x80), kNop});         // j
    d.run(2);
    CHECK_EQ(d.s().pc, kBase + 0x80);

    Cpu e;
    e.x(4) = kBase + 0x100;
    e.program({r(0x09, 4, 0, 7), kNop});          // jalr $7, $4
    e.run(2);
    CHECK_EQ(e.s().pc, kBase + 0x100);
    CHECK_EQ(e.x(7), kBase + 8);
    e.program({r(0x08, 7, 0, 0), kNop}, kBase + 0x100); // jr $7
    e.run(2);
    CHECK_EQ(e.s().pc, kBase + 8);

    Cpu f;
    f.x(1) = 5;
    f.program({regimm(16, 1, 4), kNop});           // bltzal not taken still links
    f.run(2);
    CHECK_EQ(f.x(31), kBase + 8);
    CHECK_EQ(f.s().pc, kBase + 8);
    f.program({regimm(17, 1, 4), kNop});           // bgezal taken
    f.run(2);
    CHECK_EQ(f.s().pc, kBase + 20);
    f.x(1) = 5;
    f.program({regimm(18, 1, 4), kNop});           // bltzall not taken: links, annuls
    f.step();
    CHECK_EQ(f.x(31), kBase + 8);
    CHECK_EQ(f.s().pc, kBase + 8);
    f.program({regimm(19, 1, 4), kNop});           // bgezall taken
    f.run(2);
    CHECK_EQ(f.s().pc, kBase + 20);
}

TEST_CASE("interp.branch_in_delay_slot_is_refused")
{
    Cpu c;
    c.program({i(4, 0, 0, 4), i(4, 0, 0, 8)});
    c.step();
    const auto res = c.interp.step();
    CHECK(res.reason == StopReason::BranchInDelaySlot);
    CHECK_EQ(c.s().pc, kBase + 4);
}

TEST_CASE("interp.traps_and_system_exceptions")
{
    Cpu c;
    c.x(1) = 5;
    c.x(2) = 5;
    for (const u32 w : {r(0x34, 1, 2, 0), r(0x30, 1, 2, 0), r(0x31, 1, 2, 0), regimm(9, 1, 5), regimm(10, 1, 6), regimm(12, 1, 5)}) {
        const auto res = c.stop(w);   // teq, tge, tgeu, tgeiu, tlti, teqi with 5 vs 5 / 6
        CHECK(res.reason == StopReason::Exception && res.exception == ExcCode::Tr);
        CHECK_EQ(c.s().pc, kBase);
    }
    // Non-trapping executions of every trap op.
    Cpu n;
    n.x(1) = 5;
    n.x(2) = 6;
    for (const u32 w : {r(0x34, 1, 2, 0), r(0x30, 1, 2, 0), r(0x31, 1, 2, 0), regimm(8, 1, 6), regimm(9, 1, 6), regimm(12, 1, 6)}) {
        n.exec(w);
    }
    n.x(1) = 6;
    n.x(2) = 6;
    for (const u32 w : {r(0x36, 1, 2, 0), r(0x32, 1, 2, 0), r(0x33, 1, 2, 0), regimm(10, 1, 6), regimm(11, 1, 6), regimm(14, 1, 6)}) {
        n.exec(w);
    }
    CHECK(n.raises(r(0x0C, 0, 0, 0), ExcCode::Sys).exception == ExcCode::Sys);   // syscall
    CHECK(n.raises(r(0x0D, 0, 0, 0), ExcCode::Bp).exception == ExcCode::Bp);   // break
    CHECK(n.stop(0x4C000000u).exception == ExcCode::RI);         // COP3: reserved on the EE
    n.exec(r(0x0F, 0, 0, 0, 0x10));                              // sync.p
}

TEST_CASE("interp.exception_delivery")
{
    Cpu c;
    c.interp.options().deliverExceptions = true;
    c.program({r(0x0C, 0, 0, 0)});
    const auto res = c.step();
    CHECK(res.delivered);
    using namespace p3fes::ee;
    CHECK_EQ(c.s().cop0[Cop0Reg::EPC], kBase);
    CHECK_EQ((c.s().cop0[Cop0Reg::Cause] & cause::EXCCODE_MASK) >> cause::EXCCODE_SHIFT, 8u);
    CHECK((c.s().cop0[Cop0Reg::Status] & status::EXL) != 0);
    CHECK_EQ(c.s().pc, 0x80000180u);

    // A fault in a delay slot: EPC = the branch, Cause.BD set.
    Cpu d;
    d.interp.options().deliverExceptions = true;
    d.x(1) = 0x7FFFFFFF;
    d.x(2) = 1;
    d.program({i(4, 0, 0, 4), r(0x20, 1, 2, 3)});
    d.step();
    const auto f = d.step();
    CHECK(f.delivered && f.delaySlot && f.exception == ExcCode::Ov);
    CHECK_EQ(d.s().cop0[Cop0Reg::EPC], kBase);
    CHECK((d.s().cop0[Cop0Reg::Cause] & cause::BD) != 0);

    // Misaligned fetch and the BEV vector base.
    Cpu e;
    e.interp.options().deliverExceptions = true;
    e.s().cop0[Cop0Reg::Status] |= status::BEV;
    e.s().pc = kBase + 2;
    e.step();
    CHECK_EQ(e.s().cop0[Cop0Reg::BadVAddr], kBase + 2);
    CHECK_EQ(e.s().pc, 0xBFC00380u);
}

TEST_CASE("interp.eret_and_interrupt_enable")
{
    using namespace p3fes::ee;
    Cpu c;
    c.s().cop0[Cop0Reg::EPC] = kBase + 0x40;
    c.s().cop0[Cop0Reg::Status] |= status::EXL;
    c.program({cop0co(24)});                     // eret: no delay slot
    c.step();
    CHECK_EQ(c.s().pc, kBase + 0x40);
    CHECK((c.s().cop0[Cop0Reg::Status] & status::EXL) == 0);
    c.s().cop0[Cop0Reg::ErrorEPC] = kBase + 0x80;
    c.s().cop0[Cop0Reg::Status] |= status::ERL;
    c.exec(cop0co(24));
    CHECK_EQ(c.s().pc, kBase + 0x80);
    c.exec(cop0co(56));                          // ei (kernel mode)
    CHECK((c.s().cop0[Cop0Reg::Status] & status::EIE) != 0);
    c.exec(cop0co(57));                          // di
    CHECK((c.s().cop0[Cop0Reg::Status] & status::EIE) == 0);
}

TEST_CASE("interp.zero_register_is_hardwired")
{
    Cpu c;
    c.x(1) = 9;
    c.exec(r(0x21, 1, 1, 0));
    CHECK_EQ(c.x(0), 0u);
    c.exec(mmi2(0x12, 1, 1, 0));                 // pand into $0 (128-bit)
    CHECK_EQ(c.g(0).ud[1], 0u);
}

TEST_CASE("interp.golden_loop_program")
{
    // sum = 0; for (n = 10; n != 0; --n) sum += n;   (decrement in the bne delay slot)
    Cpu c;
    c.program({
        i(9, 0, 1, 10),          // addiu $1, $0, 10
        i(9, 0, 2, 0),           // addiu $2, $0, 0
        r(0x21, 2, 1, 2),        // loop: addu $2, $2, $1
        i(5, 1, 0, 0xFFFE),      // bne $1, $0, loop  (checks n before the decrement below)
        i(9, 1, 1, 0xFFFF),      // addiu $1, $1, -1  (delay slot)
    });
    c.run(2 + 11 * 3);           // ten taken passes and a final not-taken one (adds 0)
    CHECK_EQ(c.x(2), 55u);
    CHECK_EQ(c.x(1), ~0ull);     // the last pass decremented 0 -> -1 after the not-taken check
    CHECK_EQ(c.s().pc, kBase + 20);
    CHECK_EQ(c.s().retired, 35u);
}
