// Game functions rewritten as readable C++ (docs/native-game-code.md), and the shadow verifier
// that checks them against the original code on the interpreter.
//
// A native function replaces the guest function at one entry address. Three modes:
//
//   Off     nothing is bound; the original code runs.
//   Native  the C++ runs instead of the original code (one instruction of guest time per call,
//           plus whatever guest code it calls).
//   Verify  for a sample of calls, the C++ runs on a copy of the entry state, then everything is
//           put back and the ORIGINAL code runs to the function's return. The two results are
//           compared: $v0 (functions that return a value), the callee-saved registers, $sp, $ra,
//           $f20-$f31, all of RDRAM and the scratchpad except the dead stack below the caller's
//           $sp. The original's result is kept, so a verify run behaves like a run without native
//           code; mismatches are counted and logged. Calls outside the sample run the original.
//
// Nothing here knows a game or an address: the bindings (game/<executable>) add the functions.
#pragma once

#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/hle/guest.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace p3fes::hle {

enum class NativeMode { Off, Native, Verify };

// What a guest run is for (the executor picks limits and kernel-call rules per kind):
//   NativeCall:  native code calls a guest function in Native mode.
//   ShadowCall:  native code calls a guest function while being verified; its effects are
//                discarded, so it must not make kernel calls or touch devices.
//   Reference:   the original function runs to its return while being verified; it must stop
//                (without side effects) before a kernel call or the next timed event, so the
//                run stays identical to one without native code.
enum class GuestRunKind { NativeCall, ShadowCall, Reference };
using GuestExecutor = std::function<std::string(ee::EEState& state, std::uint32_t returnAddress, GuestRunKind kind)>;

struct VerifyPolicy {
    std::uint64_t firstCalls = 200; // every one of the first N calls of each function is verified
    std::uint64_t every = 1000;     // then every Nth call (0: no more)
    std::uint32_t deadStackBytes = 0x4000; // below the caller's $sp: scratch of the callee, not compared
    bool stopOnMismatch = false;
};

struct NativeFunction {
    std::uint32_t address = 0;
    std::string name;          // the upstream decomp's name where it has one
    bool returnsValue = true;  // false: $v0 is not part of the result (void functions)
    std::function<void(Guest&)> body; // reads its arguments with Guest::arg, answers with Guest::ret
    bool returnsFloat = false; // the result is in $f0: compared there, and $v0 is not part of it
};

struct NativeFunctionStats {
    std::uint64_t calls = 0;      // times the entry was reached (outside a verification's own runs)
    std::uint64_t nativeRuns = 0; // Native mode: times the C++ ran in place of the original
    std::uint64_t verified = 0;   // Verify mode: calls compared
    std::uint64_t mismatches = 0; // ... of which differed
    std::uint64_t skipped = 0;    // Verify mode: sampled calls that could not be compared
    std::string firstMismatch;
    std::string lastSkip;
};

class NativeFunctions {
public:
    NativeFunctions(NativeMode mode, VerifyPolicy policy, GuestExecutor executor,
                    std::function<void(const std::string&)> log = {});

    void add(NativeFunction f);
    // Hooks every added function's entry (nothing in Off mode).
    void bind(FunctionHooks& hooks);

    [[nodiscard]] NativeMode mode() const noexcept { return mode_; }
    // Whether a native function of this table starts at `address`.
    [[nodiscard]] bool owns(std::uint32_t address) const noexcept { return functions_.count(address) != 0; }
    [[nodiscard]] std::size_t size() const noexcept { return functions_.size(); }
    [[nodiscard]] const NativeFunctionStats* stats(std::uint32_t address) const;
    // One line per function that was reached, in address order.
    [[nodiscard]] std::vector<std::string> report() const;
    [[nodiscard]] std::uint64_t totalMismatches() const noexcept;

private:
    struct Entry {
        NativeFunction function;
        NativeFunctionStats stats;
    };
    enum class Phase { Idle, Shadow, Reference };

    HookOutcome invoke(Entry& e, ee::EEState& state, runtime::GuestMemory& memory);
    HookOutcome runNative(Entry& e, ee::EEState& state, runtime::GuestMemory& memory, GuestRunKind calls);
    HookOutcome verify(Entry& e, ee::EEState& state, runtime::GuestMemory& memory);
    [[nodiscard]] bool sampled(std::uint64_t call) const noexcept;
    void restoreMemory(runtime::GuestMemory& memory) const;

    NativeMode mode_;
    VerifyPolicy policy_;
    GuestExecutor executor_;
    std::function<void(const std::string&)> log_;
    std::map<std::uint32_t, Entry> functions_;
    Phase phase_ = Phase::Idle;
    // Snapshots of RDRAM and the scratchpad: at entry, and after the C++ ran.
    std::vector<std::uint8_t> entryRam_, entrySpr_, nativeRam_, nativeSpr_;
};

} // namespace p3fes::hle
