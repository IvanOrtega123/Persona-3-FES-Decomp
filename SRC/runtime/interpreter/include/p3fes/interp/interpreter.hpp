// Reference interpreter for the Emotion Engine core (MIPS R5900).
//
// It executes one decoded instruction at a time on an ee::EEState and a runtime::GuestMemory and
// is the semantic oracle the JIT is tested against (docs/jit-design.md section 5,
// docs/interpreter.md). It is deliberately simple: it decodes every instruction it fetches, has no
// cache and no timing model beyond EEState::retired.
//
// Control flow follows the EEState convention: `pc` is the instruction about to execute, `nextPc`
// the one after it, and `inDelaySlot` is set while `pc` is a delay slot. A taken branch sets
// nextPc to its target; a not-taken branch-likely skips its slot.
//
// Exceptions are precise. By default the interpreter stops *before* changing any state and
// reports the exception (code, faulting pc, delay-slot flag, bad address), so an HLE kernel or a
// test can decide what happens. With Options::deliverExceptions it performs the architectural
// level-1 exception entry instead (EPC/Cause/Status/vector) and keeps running.
//
// Things outside the EE core that some instructions observe (CPCOND0 for bc0*, VU0 busy for bc2*,
// VU0 data memory, starting VU0 microprograms) come in through Environment. When a hook is
// missing, the instruction stops with StopReason::Unimplemented rather than inventing a result,
// except where the default is documented as the observable value (see Environment).
#pragma once

#include "p3fes/ee/ee_state.hpp"
#include "p3fes/mips/r5900.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>
#include <functional>
#include <span>

namespace p3fes::interp {

inline constexpr std::uint32_t kVu0DataSize = 4096; // VU0 data memory (VU User's Manual)

// Stored in EEState::exitReason when the interpreter returns.
enum class StopReason : std::uint32_t {
    None = 0,          // the instruction completed (step) / the instruction budget ran out (run)
    Exception = 1,     // an exception was raised and not delivered (see Options::deliverExceptions)
    Unimplemented = 2, // the instruction needs something this interpreter does not model yet
    BranchInDelaySlot = 3, // architecturally undefined; nothing executed
};

struct StepResult {
    StopReason reason = StopReason::None;
    ee::ExcCode exception = ee::ExcCode::Int; // valid when reason == Exception
    std::uint32_t pc = 0;          // address of the instruction concerned
    std::uint32_t badVAddr = 0;    // address errors and TLB faults
    bool delaySlot = false;        // the instruction was in a delay slot
    bool delivered = false;        // the exception was delivered (state now at the vector)
    mips::Op op = mips::Op::Invalid;
    const char* detail = "";       // human-readable reason, static storage

    [[nodiscard]] bool ok() const noexcept { return reason == StopReason::None; }
};

struct Environment {
    // Condition line 0 (bc0f/bc0t). On the PS2 it reflects DMA completion (DMAC PCR/STAT); empty
    // means "not modelled" and the branch stops as Unimplemented.
    std::function<bool()> cpcond0;
    // Condition line 2 (bc2f/bc2t): true while VU0 runs a microprogram. Empty means VU0 is never
    // running, which is accurate as long as vcallms is not supported (see vu0CallMicro).
    std::function<bool()> cpcond2;
    // VU0 data memory, 4 KiB, used by vlqi/vsqi/vlqd/vsqd/vilwr/viswr. Empty: those stop as
    // Unimplemented.
    std::span<std::uint8_t> vu0Data;
    // vcallms / vcallmsr: start a VU0 microprogram at a byte address in micro memory. Return
    // false if not handled. Empty: the instruction stops as Unimplemented.
    std::function<bool(std::uint32_t)> vu0CallMicro;
    // ctc2 to TPC, FBRST, VPU-STAT or CMSAR1, whose side effects (VU reset, starting VU1) belong
    // to the VU modules. The handler updates the control registers itself (what a write keeps is
    // register-specific). Return false if not handled. Empty: the instruction stops as Unimplemented.
    std::function<bool(ee::Vu0State& vu0, unsigned reg, std::uint32_t value)> vu0ControlWrite;
};

struct Options {
    bool deliverExceptions = false;
};

class Interpreter {
public:
    Interpreter(ee::EEState& state, runtime::GuestMemory& memory, Environment env = {}, Options options = {});

    // Fetches, decodes and executes the instruction at state.pc.
    StepResult step();
    // Executes an already decoded instruction as if it had been fetched from state.pc
    // (insn.address must equal state.pc). Used by tests and, later, by the JIT fallback path.
    StepResult execute(const mips::Instruction& insn);
    // Steps until something stops it or `maxInstructions` instructions have retired.
    StepResult run(std::uint64_t maxInstructions);

    [[nodiscard]] ee::EEState& state() noexcept { return state_; }
    [[nodiscard]] runtime::GuestMemory& memory() noexcept { return memory_; }
    [[nodiscard]] Environment& environment() noexcept { return env_; }
    [[nodiscard]] Options& options() noexcept { return options_; }

private:
    ee::EEState& state_;
    runtime::GuestMemory& memory_;
    Environment env_;
    Options options_;
};

// Level-1 exception entry as described by the EE Core User's Manual: Cause.ExcCode/CE/BD, EPC
// (only when Status.EXL was clear), BadVAddr for address/TLB errors, Status.EXL, and the vector
// (0x80000000 TLB refill, 0x80000180 common, 0x80000200 interrupt; 0xBFC00200 + offset when
// Status.BEV is set). The caller passes the state as it was at the faulting instruction.
void enterException(ee::EEState& state, ee::ExcCode code, std::uint32_t badVAddr = 0, unsigned coprocessor = 0) noexcept;

} // namespace p3fes::interp
