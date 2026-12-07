// Fast EE interpreter: the reference interpreter's semantics, executed from a decode cache in
// slices of many instructions (docs/interpreter.md, "Fast interpreter").
//
// This is still an interpreter, not a JIT: every instruction is executed by C++ code that
// switches on the decoded operation. What makes it faster than calling Interpreter::step() once
// per instruction:
//
//   * Decoded instructions are cached per guest word (CodeCache). Every fetch re-reads the guest
//     word and compares it with the cached one, so code that changes (loaded overlays, self-
//     modifying code, DMA into code) is re-decoded on its next execution, whoever wrote it.
//   * The most frequent integer, branch and load/store operations run on a fast path that reads
//     and writes RDRAM and the scratchpad directly. Everything else goes to
//     Interpreter::execute(), the reference semantics, unchanged.
//   * The caller (a run loop such as p3fes-run's) does its per-instruction bookkeeping once per
//     slice instead of once per instruction.
//
// Slices end exactly where the caller has to look at the machine again, so a run loop that does
// its checks between slices sees the same instruction stream, at the same retired counts, as one
// that does them before every Interpreter::step():
//
//   * after `budget` instructions (the caller passes the distance to its next timed event);
//   * before an instruction at a stop address (CodeCache::addStop: function starts, native
//     replacements, return addresses), or at an address outside RDRAM's kuseg view;
//   * before a load or store whose address is MMIO, and after it (devices may raise interrupts,
//     start DMA or look at the clock);
//   * after any instruction that can change interrupt or coprocessor-control state (COP0 ops,
//     ctc2, vcallms/vcallmsr) or that stops (exceptions, syscalls, unimplemented operations).
//
// The first instruction of a slice is always executed, even when it is at a stop address or
// touches MMIO, so a caller always makes progress by calling run() again.
#pragma once

#include "p3fes/interp/interpreter.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace p3fes::interp {

// Decoded instructions and stop addresses for guest code in RDRAM (kuseg view, 0x00000000 to
// 0x01FFFFFF). Shared by every FastInterpreter that runs on the same GuestMemory.
class CodeCache {
public:
    explicit CodeCache(runtime::GuestMemory& memory);
    ~CodeCache();
    CodeCache(const CodeCache&) = delete;
    CodeCache& operator=(const CodeCache&) = delete;

    // Slices stop before executing an instruction at `address` (unless it is the slice's first).
    // Addresses outside RDRAM's kuseg view are ignored: code there always runs one instruction
    // per slice.
    void addStop(std::uint32_t address);
    void removeStop(std::uint32_t address);
    [[nodiscard]] bool isStop(std::uint32_t address) const noexcept
    {
        return address < runtime::kRdramSize && ((stops_[address >> 7] >> ((address >> 2) & 31u)) & 1u) != 0;
    }

    struct Entry {
        mips::Instruction insn;
        std::uint8_t kind = 0; // FastInterpreter's classification, private
    };
    // The decoded instruction at `pc` (word aligned, < kRdramSize), decoding it if the cache has
    // no entry or the guest word changed.
    const Entry& lookup(std::uint32_t pc)
    {
        std::uint32_t word;
        std::memcpy(&word, rdram_ + pc, 4);
        if (const Page* page = pages_[pc / (kPageWords * 4u)].get()) {
            const std::uint32_t slot = (pc / 4u) % kPageWords;
            if (page->valid[slot] && page->entries[slot].insn.word == word) return page->entries[slot];
        }
        return refill(pc, word);
    }

    struct Stats {
        std::uint64_t decodes = 0;       // first decodes of a guest word
        std::uint64_t invalidations = 0; // re-decodes because the guest word changed
        std::uint64_t pages = 0;         // 4 KiB code pages with cache entries
    };
    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }

private:
    static constexpr std::uint32_t kPageWords = 1024; // 4 KiB of code
    static constexpr std::uint32_t kPages = runtime::kRdramSize / (kPageWords * 4u);
    struct Page {
        std::array<Entry, kPageWords> entries;
        std::array<bool, kPageWords> valid{};
    };

    const Entry& refill(std::uint32_t pc, std::uint32_t word);

    runtime::GuestMemory& memory_;
    const std::uint8_t* rdram_;
    std::vector<std::unique_ptr<Page>> pages_;
    std::vector<std::uint32_t> stops_; // one bit per word of RDRAM
    Stats stats_;
};

class FastInterpreter {
public:
    FastInterpreter(ee::EEState& state, runtime::GuestMemory& memory, CodeCache& cache, Environment env = {},
                    Options options = {});

    enum class SliceEnd : std::uint8_t {
        Budget,       // `budget` instructions executed
        Stop,         // the next instruction is at a stop address (or the extra stop address)
        OutsideCache, // the next instruction is not in RDRAM's kuseg view
        BeforeMmio,   // the next instruction loads or stores MMIO
        AfterEffect,  // the last instruction touched MMIO or changed COP0/COP2 control state
        Stopped,      // the last instruction did not complete (result.reason says why)
    };
    struct Slice {
        StepResult result;       // of the last instruction executed
        SliceEnd end = SliceEnd::Budget;
        std::uint64_t executed = 0; // instructions executed (including one that stopped)
    };

    // Executes at least one and at most `budget` instructions (budget 0 counts as 1).
    Slice run(std::uint64_t budget);

    // An additional stop address for this interpreter only, honoured when the instruction there is
    // not in a delay slot (the return address of a nested guest call). Empty: none.
    void setExtraStop(std::optional<std::uint32_t> address) noexcept { extraStop_ = address; }

    // Records the pc of every instruction a slice executes after its first into `ring` (size a
    // power of two) at `*position`, incrementing it: the caller records the first one itself, as
    // it does for an instruction it executes with Interpreter::step().
    void setTrace(std::span<std::uint32_t> ring, std::size_t* position) noexcept
    {
        trace_ = ring;
        tracePos_ = position;
    }

    [[nodiscard]] Interpreter& reference() noexcept { return ref_; }
    [[nodiscard]] std::uint64_t fastPathCount() const noexcept { return fast_; }
    [[nodiscard]] std::uint64_t referenceCount() const noexcept { return slow_; }

private:
    bool fastStep(const mips::Instruction& insn, std::uint8_t kind);

    ee::EEState& s_;
    runtime::GuestMemory& memory_;
    CodeCache& cache_;
    Interpreter ref_;
    std::uint8_t* rdram_;
    std::uint8_t* scratchpad_;
    std::optional<std::uint32_t> extraStop_;
    std::span<std::uint32_t> trace_;
    std::size_t* tracePos_ = nullptr;
    std::uint64_t fast_ = 0;
    std::uint64_t slow_ = 0;
};

} // namespace p3fes::interp
