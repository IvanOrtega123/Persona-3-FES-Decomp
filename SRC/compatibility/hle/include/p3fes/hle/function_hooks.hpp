// Native replacement of guest functions (docs/function-replacement.md).
//
// A hook binds a guest function entry address to a host handler. The executor checks the table
// before executing an instruction that is not in a delay slot: when the PC is a hooked entry, the
// handler runs instead of the guest code, and on `Return` the guest continues at its return
// address ($ra) exactly as if the function had executed `jr ra`. The handler reads its arguments
// from the guest registers and memory and writes its result to $v0.
//
// The table is reusable; which addresses are hooked is per executable and lives with the
// executable's bindings (game/), never here.
#pragma once

#include "p3fes/ee/ee_state.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

namespace p3fes::hle {

struct HookOutcome {
    // Return:  the handler replaced the function; continue at $ra (FunctionHooks::run moves there).
    // Stop:    the run stops with `detail`.
    // Decline: the handler did nothing; the original guest code at this entry runs instead. The
    //          executor must execute at least the entry instruction before asking again.
    // Resumed: the handler already left the state where execution continues (pc, nextPc and
    //          `retired` are the handler's business), e.g. after running the original code itself.
    enum class Action { Return, Stop, Decline, Resumed };
    Action action = Action::Return;
    std::string detail; // why the run stops (Stop only)

    static HookOutcome returned() { return {}; }
    static HookOutcome stop(std::string why) { return {Action::Stop, std::move(why)}; }
    static HookOutcome declined() { return {Action::Decline, {}}; }
    static HookOutcome resumed() { return {Action::Resumed, {}}; }
};

using HookHandler = std::function<HookOutcome(ee::EEState&, runtime::GuestMemory&)>;

struct Hook {
    std::uint32_t address = 0;
    std::string name; // descriptive; Sony names only where the executable proves them
    HookHandler handler;
    std::uint64_t calls = 0;
};

class FunctionHooks {
public:
    // Throws std::invalid_argument for an unaligned or already hooked address.
    void add(std::uint32_t address, std::string name, HookHandler handler);

    [[nodiscard]] Hook* find(std::uint32_t pc) noexcept;
    [[nodiscard]] bool empty() const noexcept { return hooks_.empty(); }
    [[nodiscard]] const std::unordered_map<std::uint32_t, Hook>& all() const noexcept { return hooks_; }

    // Runs the hook at state.pc if there is one and the PC is not a delay slot. Returns nullptr
    // when nothing ran; otherwise the hook, with `outcome` set. On Return the state continues at
    // $ra and `retired` advances by one (the call costs one instruction of guest time).
    Hook* run(ee::EEState& state, runtime::GuestMemory& memory, HookOutcome& outcome);

private:
    std::unordered_map<std::uint32_t, Hook> hooks_;
};

// Guest calling convention helpers (o32-style as used by the PS2 SDK: $a0-$a3 then $t0-$t3).
std::uint32_t argument(const ee::EEState& s, unsigned index) noexcept;
// Writes a 32-bit result to $v0, sign-extended as MIPS keeps 32-bit values in 64-bit registers.
void setResult(ee::EEState& s, std::uint32_t value) noexcept;

} // namespace p3fes::hle
