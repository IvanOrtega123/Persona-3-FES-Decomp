// Shared helpers for the interpreter tests: an instruction encoder (independent of the decoder's
// tables: encodings are written from the EE manual layouts) and a small CPU fixture.
#pragma once

#include "support/test_framework.hpp"

#include "p3fes/ee/ee_state.hpp"
#include "p3fes/interp/interpreter.hpp"
#include "p3fes/mips/r5900.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <set>

namespace itest {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

// Every op the fixture executed successfully; test_main.cpp requires all 351 to appear.
std::set<p3fes::mips::Op>& coverage();

namespace enc {
constexpr u32 r(u32 funct, u32 rs, u32 rt, u32 rd, u32 sa = 0)
{
    return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct;
}
constexpr u32 i(u32 op, u32 rs, u32 rt, u32 imm) { return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFFu); }
constexpr u32 regimm(u32 sub, u32 rs, u32 imm) { return i(1, rs, sub, imm); }
constexpr u32 j(u32 op, u32 target) { return (op << 26) | ((target >> 2) & 0x03FFFFFFu); }
constexpr u32 mmi(u32 funct, u32 rs, u32 rt, u32 rd, u32 sa = 0) { return (0x1Cu << 26) | r(funct, rs, rt, rd, sa); }
constexpr u32 mmi0(u32 sub, u32 rs, u32 rt, u32 rd) { return mmi(0x08, rs, rt, rd, sub); }
constexpr u32 mmi1(u32 sub, u32 rs, u32 rt, u32 rd) { return mmi(0x28, rs, rt, rd, sub); }
constexpr u32 mmi2(u32 sub, u32 rs, u32 rt, u32 rd) { return mmi(0x09, rs, rt, rd, sub); }
constexpr u32 mmi3(u32 sub, u32 rs, u32 rt, u32 rd) { return mmi(0x29, rs, rt, rd, sub); }
constexpr u32 cop(u32 n, u32 rs, u32 rt, u32 rd, u32 low11 = 0) { return ((0x10u + n) << 26) | (rs << 21) | (rt << 16) | (rd << 11) | low11; }
constexpr u32 cop0co(u32 funct) { return cop(0, 16, 0, 0, funct); }
constexpr u32 fpu(u32 funct, u32 ft, u32 fs, u32 fd) { return cop(1, 16, ft, fs, (fd << 6) | funct); }
// VU0 macro special1 / special2.
constexpr u32 vu1(u32 funct, u32 dest, u32 ft, u32 fs, u32 fd)
{
    return (0x12u << 26) | (1u << 25) | (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct;
}
constexpr u32 vu2(u32 index, u32 dest, u32 ft, u32 fs) { return vu1(0x3Cu | (index & 3u), dest, ft, fs, index >> 2); }
constexpr u32 kNop = 0;
} // namespace enc

// Float bit patterns used across the tests.
namespace fl {
constexpr u32 one = 0x3F800000u, two = 0x40000000u, three = 0x40400000u, four = 0x40800000u;
constexpr u32 half = 0x3F000000u, six = 0x40C00000u, seven = 0x40E00000u, minusOne = 0xBF800000u;
constexpr u32 max = 0x7FFFFFFFu, negMax = 0xFFFFFFFFu;
} // namespace fl

constexpr u32 kBase = 0x00100000u; // where test programs are placed

struct Cpu {
    std::unique_ptr<p3fes::ee::EEState> state = std::make_unique<p3fes::ee::EEState>();
    p3fes::runtime::GuestMemory mem;
    std::array<std::uint8_t, p3fes::interp::kVu0DataSize> vu0Data{};
    p3fes::interp::Interpreter interp{*state, mem};

    Cpu()
    {
        using namespace p3fes::ee;
        resetPowerOn(*state, kBase);
        // Kernel mode, normal vectors, all coprocessors usable.
        state->cop0[Cop0Reg::Status] = status::CU0 | status::CU1 | status::CU2;
        state->fpu.fcr31 = 0;
        interp.environment().vu0Data = vu0Data;
    }

    p3fes::ee::EEState& s() { return *state; }
    p3fes::ee::GuestGpr& g(unsigned r) { return state->gpr[r]; }
    u64& x(unsigned r) { return state->gpr[r].ud[0]; }

    // Places a program at kBase and points pc at it.
    void program(std::initializer_list<u32> words, u32 at = kBase)
    {
        u32 a = at;
        for (const u32 w : words) {
            mem.store32(a, w);
            a += 4;
        }
        state->pc = at;
        state->nextPc = at + 4;
        state->inDelaySlot = 0;
    }

    p3fes::interp::StepResult step()
    {
        const p3fes::interp::StepResult r = interp.step();
        if (r.ok() && !r.delivered) coverage().insert(r.op);
        return r;
    }

    // Executes one instruction word at the current pc and requires it to complete.
    p3fes::interp::StepResult exec(u32 word)
    {
        mem.store32(state->pc, word);
        const p3fes::interp::StepResult r = step();
        if (!r.ok()) {
            throw p3fes::test::Failure(std::string("instruction stopped: ") + r.detail + " (" +
                                       std::string(p3fes::mips::info(r.op).mnemonic) + ")");
        }
        return r;
    }

    // Executes one instruction expected to stop; returns the result.
    p3fes::interp::StepResult stop(u32 word)
    {
        mem.store32(state->pc, word);
        return interp.step();
    }

    // Executes one instruction whose defined behaviour is to raise `code` (syscall, break...);
    // counts it as covered when it does.
    p3fes::interp::StepResult raises(u32 word, p3fes::ee::ExcCode code)
    {
        const auto r = stop(word);
        if (r.reason == p3fes::interp::StopReason::Exception && r.exception == code) coverage().insert(r.op);
        return r;
    }

    void run(unsigned n)
    {
        for (unsigned k = 0; k < n; ++k) {
            const auto r = step();
            if (!r.ok()) throw p3fes::test::Failure(std::string("program stopped: ") + r.detail);
        }
    }
};

} // namespace itest
