// Internal interface shared by the interpreter's translation units. Not installed.
#pragma once

#include "p3fes/interp/interpreter.hpp"

#include <cstdint>

namespace p3fes::interp::detail {

enum class Flow : std::uint8_t {
    Next,           // fall through to nextPc
    BranchTaken,    // delay slot next, then `target`
    BranchNotTaken, // delay slot next, then the instruction after it
    LikelyNotTaken, // branch-likely not taken: the delay slot is skipped
    Eret,           // jump to `target` with no delay slot
};

// What executing one instruction did. When `stop` is not None nothing guest-visible was written
// (apart from writes to hardwired registers, which the caller undoes).
struct Outcome {
    StopReason stop = StopReason::None;
    ee::ExcCode exception = ee::ExcCode::Int;
    std::uint32_t badVAddr = 0;
    unsigned coprocessor = 0; // Cause.CE for CpU
    Flow flow = Flow::Next;
    std::uint32_t target = 0;
    const char* detail = "";

    static Outcome fault(ee::ExcCode code, std::uint32_t badVAddr, const char* detail) noexcept;
    static Outcome copUnusable(unsigned coprocessor) noexcept;
    static Outcome unimplemented(const char* detail) noexcept;
    static Outcome branch(bool taken, bool likely, std::uint32_t target) noexcept;
};

// Guest memory accesses with EE exception mapping (misaligned -> AdEL/AdES, unmapped -> TLBL/TLBS).
struct Bus {
    runtime::GuestMemory& memory;

    Outcome read(std::uint32_t vaddr, unsigned size, std::uint64_t& out) noexcept;
    Outcome write(std::uint32_t vaddr, unsigned size, std::uint64_t value) noexcept;
    Outcome read128(std::uint32_t vaddr, runtime::U128& out) noexcept;
    Outcome write128(std::uint32_t vaddr, const runtime::U128& value) noexcept;
};

// COP2: transfers, bc2*, lqc2/sqc2 and VU0 macro-mode operations (vu0_macro.cpp).
Outcome executeCop2(ee::EEState& state, Bus bus, Environment& env, const mips::Instruction& insn);

} // namespace p3fes::interp::detail
