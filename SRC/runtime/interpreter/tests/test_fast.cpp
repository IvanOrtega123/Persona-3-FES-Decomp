// FastInterpreter against the reference interpreter (AGENTS.md 12.2: differential tests).
//
// Random programs mixing fast-path and reference-path operations run on two identical machines:
// one through FastInterpreter::run() slices of random sizes, the other one Interpreter::step() at a
// time for the same number of instructions. After every slice the whole EEState, the data areas
// and the step results must be identical. Further tests cover the slice rules (stop addresses,
// MMIO, side effects, budget) and re-decoding of changed code.
#include "interp_test_support.hpp"

#include "p3fes/interp/fast_interpreter.hpp"

#include <cstring>
#include <random>
#include <vector>

using namespace itest;
using namespace itest::enc;
using p3fes::interp::CodeCache;
using p3fes::interp::FastInterpreter;
using p3fes::interp::StopReason;

namespace {

constexpr u32 kData = 0x00200000u;      // RDRAM data block (r16)
constexpr u32 kSpr = 0x70000000u;       // scratchpad (r17)
constexpr u32 kUncached = 0x20200000u;  // uncached mirror of kData (r18)
constexpr u32 kMmio = 0x10003800u;      // unclaimed MMIO: the logging stub (r19)
constexpr unsigned kProgramWords = 192;

struct Machine {
    std::unique_ptr<p3fes::ee::EEState> state = std::make_unique<p3fes::ee::EEState>();
    p3fes::runtime::GuestMemory mem;
};

// Registers random code may write: not the bases r16..r24.
constexpr unsigned kWritable[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 25, 26, 27, 28, 29, 30, 31};

struct Generator {
    std::mt19937 rng;
    explicit Generator(unsigned seed) : rng(seed) {}

    u32 pick(u32 n) { return std::uniform_int_distribution<u32>(0, n - 1)(rng); }
    u32 dst() { return kWritable[pick(sizeof kWritable / sizeof kWritable[0])]; }
    u32 src() { return pick(32); }
    u32 base() { return 16 + pick(4); } // r16..r19 (r19 = MMIO)
    u32 ramBase() { return 16 + pick(3); }

    // One instruction at program index `at`.
    u32 instruction(unsigned at)
    {
        const auto branchOff = [&] {
            const int target = static_cast<int>(pick(kProgramWords - 2));
            return static_cast<u32>(target - static_cast<int>(at) - 1) & 0xFFFFu;
        };
        const auto memOff = [&](u32 size) { return (pick(0x100) * 16u + pick(16u / size) * size) & 0xFFFu; };
        switch (pick(40)) {
        // Fast path: shifts, ALU, compare, moves
        case 0: return r(std::array<u32, 6>{0, 2, 3, 0x38, 0x3A, 0x3B}[pick(6)], 0, src(), dst(), pick(32));
        case 1: return r(std::array<u32, 3>{0x3C, 0x3E, 0x3F}[pick(3)], 0, src(), dst(), pick(32));
        case 2: return r(std::array<u32, 6>{4, 6, 7, 0x14, 0x16, 0x17}[pick(6)], src(), src(), dst());
        case 3: case 4:
            return r(std::array<u32, 11>{0x21, 0x23, 0x2D, 0x2F, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2B, 0x0A}[pick(11)], src(), src(), dst());
        case 5: return r(0x0B, src(), src(), dst());
        case 6: case 7: {
            const u32 imm = std::array<u32, 6>{0, 1, 2, 0xFFFF, 0x8000, 0x7FFF}[pick(6)];
            return i(std::array<u32, 7>{9, 10, 11, 12, 13, 14, 25}[pick(7)], src(), dst(), pick(2) ? imm : pick(0x10000));
        }
        case 8: return i(15, 0, dst(), pick(0x10000));
        case 9: return r(std::array<u32, 4>{0x10, 0x12, 0x18, 0x19}[pick(4)], src(), src(), dst());
        case 10: return mmi2(std::array<u32, 3>{0x12, 0x13, 0x0E}[pick(3)], src(), src(), dst());
        case 11: return mmi3(std::array<u32, 3>{0x12, 0x13, 0x0E}[pick(3)], src(), src(), dst());
        // Fast path: branches and jumps
        case 12: case 13: return i(std::array<u32, 8>{4, 5, 6, 7, 20, 21, 22, 23}[pick(8)], src(), src(), branchOff());
        case 14: return regimm(std::array<u32, 4>{0, 1, 2, 3}[pick(4)], src(), branchOff());
        case 15: return j(2 + pick(2), kBase + 4u * pick(kProgramWords - 2));
        case 16: return r(8, 20 + pick(4), 0, 0);              // jr to a program address
        case 17: return r(9, 20 + pick(4), 0, dst());          // jalr
        // Fast path: loads and stores (r19 bases go to MMIO: the slice must end around them)
        case 18: case 19: {
            const u32 op = std::array<u32, 8>{32, 36, 33, 37, 35, 39, 55, 30}[pick(8)];
            const u32 size = op == 32 || op == 36 ? 1 : op == 33 || op == 37 ? 2 : op == 35 || op == 39 ? 4 : op == 55 ? 8 : 16;
            return i(op, pick(8) == 0 ? 19 : ramBase(), dst(), memOff(size));
        }
        case 20: case 21: {
            const u32 op = std::array<u32, 5>{40, 41, 43, 63, 31}[pick(5)];
            const u32 size = op == 40 ? 1 : op == 41 ? 2 : op == 43 ? 4 : op == 63 ? 8 : 16;
            return i(op, pick(8) == 0 ? 19 : ramBase(), src(), memOff(size));
        }
        // Reference path: trapping ALU, divide, HI/LO moves, MMI, unaligned, FPU transfers, COP0
        case 22: return r(std::array<u32, 4>{0x20, 0x22, 0x2C, 0x2E}[pick(4)], src(), src(), dst());
        case 23: return i(std::array<u32, 2>{8, 24}[pick(2)], src(), dst(), pick(0x10000));
        case 24: return r(std::array<u32, 4>{0x1A, 0x1B, 0x11, 0x13}[pick(4)], src(), src(), 0);
        case 25: return mmi0(std::array<u32, 4>{0x00, 0x01, 0x08, 0x09}[pick(4)], src(), src(), dst());
        case 26: return mmi(0x00, src(), src(), dst()); // madd
        case 27: return i(std::array<u32, 7>{34, 38, 42, 46, 26, 27, 44}[pick(7)], ramBase(), dst(), pick(0x1000));
        case 28: return i(std::array<u32, 2>{49, 57}[pick(2)], ramBase(), pick(32), memOff(4)); // lwc1/swc1
        case 29: return cop(0, 0, dst(), 12);  // mfc0 Status
        case 30: return regimm(std::array<u32, 2>{0x10, 0x11}[pick(2)], src(), branchOff()); // bltzal/bgezal
        case 31: return r(0x0F, 0, 0, 0); // sync
        case 32: return cop(1, std::array<u32, 2>{0, 4}[pick(2)], dst(), pick(32)); // mfc1 / mtc1
        case 33: return fpu(0x06, 0, pick(32), pick(32)) | (16u << 21); // mov.s
        case 34: return cop(1, 8, pick(4), 0) | (branchOff() & 0xFFFFu); // bc1f/bc1t/bc1fl/bc1tl
        case 35: return fpu(std::array<u32, 3>{0x00, 0x32, 0x34}[pick(3)], pick(32), pick(32), pick(32)); // add.s, c.eq.s, c.lt.s
        case 36: return i(47, ramBase(), 0, pick(0x1000)); // cache
        default: return kNop + (pick(4) == 0 ? 0 : r(0x21, src(), src(), dst()));
        }
    }
};

void setUp(Machine& m, unsigned seed, const std::vector<u32>& program)
{
    using namespace p3fes::ee;
    resetPowerOn(*m.state, kBase);
    m.state->cop0[Cop0Reg::Status] = status::CU0 | status::CU1 | status::CU2;
    std::mt19937_64 rng(seed * 7919u + 1u);
    // Values from a small pool collide often (equal operands, boundaries), random ones do not.
    const u64 pool[] = {0, 1, 2, 0xFFFFFFFFFFFFFFFFull, 0x7FFFFFFFull, 0xFFFFFFFF80000000ull, 0x80000000ull,
                        0xFFFFull, 0xFFFFFFFFFFFF8000ull, 0x8000ull, 31, 32, 63, 0x7FFFFFFFFFFFFFFFull};
    auto value = [&]() -> u64 { return (rng() % 3) == 0 ? rng() : pool[rng() % (sizeof pool / sizeof pool[0])]; };
    for (unsigned r = 1; r < 32; ++r) {
        m.state->gpr[r].ud[0] = value();
        m.state->gpr[r].ud[1] = value();
    }
    m.state->gpr[16].ud[0] = kData;
    m.state->gpr[17].ud[0] = kSpr;
    m.state->gpr[18].ud[0] = kUncached;
    m.state->gpr[19].ud[0] = kMmio;
    for (unsigned r = 20; r < 24; ++r) m.state->gpr[r].ud[0] = kBase + 4u * static_cast<u32>(rng() % (kProgramWords - 2));
    m.state->hi.ud[0] = rng();
    m.state->lo.ud[0] = rng();
    for (u32 a = 0; a < 0x1000; a += 8) {
        const u64 v = rng();
        m.mem.store64(kData + a, v);
        m.mem.store64(kSpr + a, v ^ 0x5555);
    }
    u32 a = kBase;
    for (const u32 w : program) {
        m.mem.store32(a, w);
        a += 4;
    }
}

bool sameData(Machine& x, Machine& y)
{
    std::vector<std::uint8_t> a(0x1000), b(0x1000);
    x.mem.readBytes(kData, a);
    y.mem.readBytes(kData, b);
    if (a != b) return false;
    x.mem.readBytes(kSpr, a);
    y.mem.readBytes(kSpr, b);
    return a == b;
}

} // namespace

TEST_CASE("fast.random_programs_match_the_reference")
{
    std::uint64_t compared = 0;
    std::uint64_t fastOps = 0;
    for (unsigned seed = 1; seed <= 300; ++seed) {
        Generator gen(seed);
        std::vector<u32> program;
        for (unsigned n = 0; n < kProgramWords - 2; ++n) {
            // No control transfer in a delay slot (architecturally undefined; both stop on it).
            const bool slot = n > 0 && p3fes::mips::decode(program.back(), kBase + 4u * (n - 1)).has(p3fes::mips::kDelaySlot);
            u32 w = gen.instruction(n);
            while (slot && p3fes::mips::decode(w, kBase + 4u * n).has(p3fes::mips::kDelaySlot)) w = gen.instruction(n);
            program.push_back(w);
        }
        program.push_back(j(2, kBase));
        program.push_back(kNop);

        Machine ref, fast;
        setUp(ref, seed, program);
        setUp(fast, seed, program);
        p3fes::interp::Interpreter refInterp(*ref.state, ref.mem);
        CodeCache cache(fast.mem);
        FastInterpreter fastInterp(*fast.state, fast.mem, cache);
        for (unsigned n = 0; n < 8; ++n) cache.addStop(kBase + 4u * gen.pick(kProgramWords));

        std::mt19937 budgets(seed);
        bool stopped = false;
        for (unsigned slice = 0; slice < 400 && !stopped; ++slice) {
            const auto out = fastInterp.run(1 + budgets() % 40);
            CHECK(out.executed >= 1);
            p3fes::interp::StepResult last;
            for (std::uint64_t k = 0; k < out.executed; ++k) {
                last = refInterp.step();
                if (!last.ok()) {
                    CHECK_EQ(k + 1, out.executed); // the fast slice stopped at the same instruction
                    break;
                }
            }
            CHECK(last.reason == out.result.reason);
            CHECK(last.exception == out.result.exception);
            CHECK_EQ(last.pc, out.result.pc);
            CHECK(last.op == out.result.op);
            CHECK(*ref.state == *fast.state);
            CHECK(sameData(ref, fast));
            compared += out.executed;
            if (out.end == FastInterpreter::SliceEnd::Stop) CHECK(cache.isStop(fast.state->pc));
            if (!out.result.ok()) {
                // An exception (overflow trap...): skip the instruction on both machines and go on,
                // unless it sits in a delay slot.
                if (fast.state->inDelaySlot != 0) {
                    stopped = true;
                } else {
                    for (auto* st : {ref.state.get(), fast.state.get()}) {
                        st->pc += 4;
                        st->nextPc = st->pc + 4;
                    }
                }
            }
        }
        fastOps += fastInterp.fastPathCount();
    }
    CHECK(compared > 50'000);
    CHECK(fastOps > compared / 3); // the fast path was really exercised
}

TEST_CASE("fast.slice_ends_before_and_after_mmio")
{
    Cpu c;
    c.program({i(9, 0, 1, 5), i(9, 1, 1, 1), i(35, 19, 2, 0), i(9, 1, 1, 1), j(2, kBase), kNop});
    c.x(19) = kMmio;
    CodeCache cache(c.mem);
    FastInterpreter f(c.s(), c.mem, cache);
    auto out = f.run(100);
    CHECK(out.end == FastInterpreter::SliceEnd::BeforeMmio);
    CHECK_EQ(out.executed, 2u);
    CHECK_EQ(c.s().pc, kBase + 8);
    out = f.run(100); // the MMIO load is the slice's first instruction: it runs, then the slice ends
    CHECK(out.end == FastInterpreter::SliceEnd::AfterEffect);
    CHECK_EQ(out.executed, 1u);
    CHECK_EQ(c.x(1), 6u);
    out = f.run(3);
    CHECK(out.end == FastInterpreter::SliceEnd::Budget);
    CHECK_EQ(out.executed, 3u);
    CHECK_EQ(c.s().pc, kBase);
}

TEST_CASE("fast.slice_ends_after_cop0_and_on_stops")
{
    Cpu c;
    c.program({i(9, 0, 1, 5), cop(0, 4, 1, 14) /* mtc0 EPC */, i(9, 1, 1, 1), i(9, 1, 1, 1), kNop});
    CodeCache cache(c.mem);
    cache.addStop(kBase + 12);
    FastInterpreter f(c.s(), c.mem, cache);
    auto out = f.run(100);
    CHECK(out.end == FastInterpreter::SliceEnd::AfterEffect);
    CHECK_EQ(out.executed, 2u);
    out = f.run(100);
    CHECK(out.end == FastInterpreter::SliceEnd::Stop);
    CHECK_EQ(c.s().pc, kBase + 12);
    out = f.run(1); // a stop address does not stop the slice's first instruction
    CHECK_EQ(out.executed, 1u);
    CHECK_EQ(c.x(1), 7u);
    // The extra stop address only applies outside delay slots.
    c.program({i(9, 0, 1, 0), i(4, 0, 0, 1) /* beq +1 */, i(9, 1, 1, 1), i(9, 1, 1, 1), kNop});
    CodeCache cache2(c.mem);
    FastInterpreter f2(c.s(), c.mem, cache2);
    f2.setExtraStop(kBase + 8);
    out = f2.run(4);
    CHECK(out.end == FastInterpreter::SliceEnd::Budget);
    CHECK_EQ(c.s().pc, kBase + 16);
    CHECK_EQ(c.x(1), 2u); // the delay slot at kBase + 8 ran; the stop is only for kBase + 8 outside a slot
}

TEST_CASE("fast.changed_code_is_decoded_again")
{
    Cpu c;
    c.program({i(9, 0, 1, 1), j(2, kBase + 8), kNop});
    CodeCache cache(c.mem);
    FastInterpreter f(c.s(), c.mem, cache);
    f.run(3);
    CHECK_EQ(c.x(1), 1u);
    c.mem.store32(kBase, i(9, 0, 1, 42)); // another writer (a loader, DMA) changes the code
    c.s().pc = kBase;
    c.s().nextPc = kBase + 4;
    f.run(1);
    CHECK_EQ(c.x(1), 42u);
    CHECK_EQ(cache.stats().invalidations, 1u);
    // A guest store into its own code: the new word runs the next time it is reached.
    c.program({i(43, 2, 3, 12) /* sw r3, 12(r2) */, kNop, kNop, i(9, 0, 1, 7), j(2, kBase + 16), kNop});
    c.x(2) = kBase;
    c.x(3) = i(9, 0, 1, 99);
    f.run(4);
    CHECK_EQ(c.x(1), 99u);
}

TEST_CASE("fast.exceptions_match_the_reference")
{
    Cpu c;
    c.program({i(35, 2, 1, 2) /* lw r1, 2(r2): misaligned */});
    c.x(2) = kData;
    CodeCache cache(c.mem);
    FastInterpreter f(c.s(), c.mem, cache);
    const auto out = f.run(10);
    CHECK(out.end == FastInterpreter::SliceEnd::Stopped);
    CHECK(out.result.reason == StopReason::Exception);
    CHECK(out.result.exception == p3fes::ee::ExcCode::AdEL);
    CHECK_EQ(c.s().pc, kBase);
    c.program({r(0x0C, 0, 0, 0) /* syscall */});
    const auto sys = f.run(10);
    CHECK(sys.result.exception == p3fes::ee::ExcCode::Sys);
    CHECK_EQ(sys.executed, 1u);
}
