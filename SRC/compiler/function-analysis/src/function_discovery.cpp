#include "p3fes/analysis/function_discovery.hpp"

#include "p3fes/mips/r5900.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_set>

namespace p3fes::analysis {
namespace {

using mips::Instruction;
using mips::Op;

struct Walk {
    std::uint32_t end = 0;
    bool clean = true;
    bool escapes = false;
    bool returns = false;
    std::uint32_t unresolved = 0;
    std::vector<std::uint32_t> visited;      // sorted after the walk
    std::vector<std::uint32_t> calls;        // one entry per call site
    std::vector<std::uint32_t> tailJumps;    // `j` targets outside [start, next known start)
    std::vector<std::uint32_t> constants;    // lui/addiu and lui/ori results
    std::vector<JumpTable> tables;
};

class Analyzer {
public:
    Analyzer(std::span<const std::uint8_t> image, std::uint32_t base, const DiscoveryOptions& options)
        : image_(image), base_(base), limit_(base + static_cast<std::uint32_t>(image.size() & ~std::size_t{3})),
          options_(options)
    {
    }

    bool inImage(std::uint32_t a) const noexcept { return (a & 3u) == 0 && a >= base_ && a < limit_; }

    std::uint32_t word(std::uint32_t a) const noexcept
    {
        const std::size_t o = a - base_;
        return static_cast<std::uint32_t>(image_[o]) | static_cast<std::uint32_t>(image_[o + 1]) << 8 |
               static_cast<std::uint32_t>(image_[o + 2]) << 16 | static_cast<std::uint32_t>(image_[o + 3]) << 24;
    }

    Instruction at(std::uint32_t a) const noexcept { return mips::decode(word(a), a); }

    std::uint32_t base() const noexcept { return base_; }
    std::uint32_t limit() const noexcept { return limit_; }

    // Follows control flow from `start` without entering calls; stops at any address in `stops`
    // other than `start` itself (another function's entry: a tail call or a fall-through).
    Walk walk(std::uint32_t start, const std::set<std::uint32_t>& stops, std::uint32_t codeLimit) const
    {
        Walk w;
        const auto nextIt = stops.upper_bound(start);
        const std::uint32_t nextStart = nextIt == stops.end() ? codeLimit : *nextIt;
        std::unordered_set<std::uint32_t> seen;
        std::vector<std::uint32_t> work{start};
        auto good = [&](std::uint32_t a) { return inImage(a) && a < codeLimit; };

        while (!work.empty()) {
            std::uint32_t a = work.back();
            work.pop_back();
            // Register -> (value, address of the lui) for constants built in straight-line code.
            std::array<std::optional<std::uint32_t>, 32> lui{};
            for (;;) {
                if (seen.count(a) != 0) break;
                if (a != start && stops.count(a) != 0) break;
                if (!good(a)) {
                    w.escapes = true;
                    w.clean = false;
                    break;
                }
                seen.insert(a);
                const Instruction insn = at(a);
                if (!insn.valid() || insn.nonCanonical) {
                    w.clean = false;
                    break;
                }
                trackConstant(insn, lui, w);
                if (!insn.has(mips::kDelaySlot)) {
                    if (insn.op == Op::Eret) break;
                    a += 4;
                    continue;
                }

                const std::uint32_t ds = a + 4;
                if (!good(ds)) {
                    w.escapes = true;
                    w.clean = false;
                    break;
                }
                seen.insert(ds);
                const Instruction slot = at(ds);
                if (!slot.valid() || slot.nonCanonical || slot.has(mips::kDelaySlot) || slot.op == Op::Eret) {
                    w.clean = false;
                    break;
                }
                trackConstant(slot, lui, w);

                const auto target = mips::directTarget(insn);
                if (insn.op == Op::Jal || (insn.has(mips::kBranch) && insn.has(mips::kLink))) {
                    if (target) w.calls.push_back(*target);
                    a += 8;
                    continue;
                }
                if (insn.op == Op::Jalr) {
                    a += 8;
                    continue;
                }
                if (insn.op == Op::J) {
                    if (*target < start || *target >= nextStart) {
                        w.tailJumps.push_back(*target);
                    } else if (stops.count(*target) == 0 || *target == start) {
                        work.push_back(*target);
                    }
                    break;
                }
                if (insn.op == Op::Jr) {
                    if (insn.rs == 31) {
                        w.returns = true;
                    } else if (auto table = jumpTable(start, a, insn.rs, codeLimit)) {
                        for (std::uint32_t i = 0; i < table->entries; ++i) work.push_back(word(table->tableAddress + 4 * i));
                        w.tables.push_back(*table);
                    } else {
                        ++w.unresolved;
                    }
                    break;
                }
                // Conditional (or always-taken) PC-relative branch.
                work.push_back(*target);
                if (mips::endsBlockUnconditionally(insn)) break;
                a += 8;
            }
        }
        w.visited.assign(seen.begin(), seen.end());
        std::sort(w.visited.begin(), w.visited.end());
        w.end = w.visited.empty() ? start : w.visited.back() + 4;
        return w;
    }

private:
    static void trackConstant(const Instruction& insn, std::array<std::optional<std::uint32_t>, 32>& lui, Walk& w)
    {
        switch (insn.op) {
        case Op::Lui:
            lui[insn.rt] = insn.uimm << 16;
            return;
        case Op::Addiu:
            if (lui[insn.rs]) w.constants.push_back(*lui[insn.rs] + static_cast<std::uint32_t>(insn.simm));
            break;
        case Op::Ori:
            if (lui[insn.rs]) w.constants.push_back(*lui[insn.rs] | insn.uimm);
            break;
        default:
            break;
        }
        // Any write to a tracked register ends its constant (conservatively: rt and rd).
        lui[insn.rt].reset();
        lui[insn.rd].reset();
    }

    // Recognizes the compiler's switch idiom ending at `jr reg` (address `jrAddr`), as emitted by
    // the Metrowerks compiler in this game (observed, docs/function-discovery.md):
    //   sltiu at, idx, N; beq at, zero, default; lui rA, hi; addiu rA, rA, lo; sll idx, idx, 2;
    //   addu rB, idx, rA; lw reg, off(rB); jr reg
    // The addiu may be missing (the low half then sits in the lw offset). The table holds N
    // absolute 32-bit targets. Only straight-line code before the jr is read.
    std::optional<JumpTable> jumpTable(std::uint32_t start, std::uint32_t jrAddr, std::uint8_t reg,
                                       std::uint32_t codeLimit) const
    {
        const std::uint32_t lowest = jrAddr - start > 4 * 24 ? jrAddr - 4 * 24 : start;
        std::optional<std::int32_t> off;
        std::uint8_t baseReg = 0;
        std::optional<std::array<std::uint8_t, 2>> sumRegs;
        std::optional<std::uint8_t> constReg;
        std::int32_t lo = 0;
        std::optional<std::uint32_t> hi;
        std::optional<std::uint32_t> bound;
        auto inSum = [&](std::uint8_t r) { return sumRegs && ((*sumRegs)[0] == r || (*sumRegs)[1] == r); };
        for (std::uint32_t a = jrAddr; a > lowest;) {
            a -= 4;
            const Instruction insn = at(a);
            if (!off) {
                if (insn.op == Op::Lw && insn.rt == reg) {
                    off = insn.simm;
                    baseReg = insn.rs;
                }
            } else if (!sumRegs) {
                if (insn.op == Op::Addu && insn.rd == baseReg) sumRegs = std::array<std::uint8_t, 2>{insn.rs, insn.rt};
            } else if (!hi) {
                if (!constReg && insn.op == Op::Addiu && insn.rs == insn.rt && inSum(insn.rt)) {
                    constReg = insn.rt;
                    lo = insn.simm;
                } else if (insn.op == Op::Lui && (constReg ? insn.rt == *constReg : inSum(insn.rt))) {
                    hi = insn.uimm << 16;
                }
            }
            if (!bound && insn.op == Op::Sltiu && insn.simm > 0) bound = static_cast<std::uint32_t>(insn.simm);
            if (hi && bound) break;
        }
        if (!off || !hi || !bound || *bound > options_.maxTableEntries) return std::nullopt;
        JumpTable t;
        t.jumpAddress = jrAddr;
        t.tableAddress = *hi + static_cast<std::uint32_t>(lo) + static_cast<std::uint32_t>(*off);
        t.entries = *bound;
        for (std::uint32_t i = 0; i < t.entries; ++i) {
            const std::uint32_t slot = t.tableAddress + 4 * i;
            if (!inImage(slot)) return std::nullopt;
            const std::uint32_t target = word(slot);
            if (!inImage(target) || target >= codeLimit || target < start) return std::nullopt;
        }
        return t;
    }

    std::span<const std::uint8_t> image_;
    std::uint32_t base_;
    std::uint32_t limit_;
    DiscoveryOptions options_;
};

struct StartInfo {
    StartEvidence evidence;
    std::uint32_t callSites = 0;
};

} // namespace

std::string_view toString(StartEvidence e) noexcept
{
    switch (e) {
    case StartEvidence::Entry: return "entry";
    case StartEvidence::Call: return "call";
    case StartEvidence::TailJump: return "tail_jump";
    case StartEvidence::AddressConstant: return "address_const";
    case StartEvidence::DataPointer: return "data_pointer";
    case StartEvidence::Gap: return "gap";
    }
    return "unknown";
}

Discovery discoverFunctions(std::span<const std::uint8_t> image, std::uint32_t base, const DiscoveryOptions& options)
{
    const Analyzer an(image, base, options);
    if (!an.inImage(options.entry)) throw std::invalid_argument("entry point outside the image or misaligned");

    std::map<std::uint32_t, StartInfo> starts;
    std::set<std::uint32_t> startSet;
    auto addStart = [&](std::uint32_t a, StartEvidence e) {
        if (starts.emplace(a, StartInfo{e}).second) {
            startSet.insert(a);
            return true;
        }
        return false;
    };

    // Phase 1: everything reachable by calls from the entry point.
    addStart(options.entry, StartEvidence::Entry);
    std::uint32_t codeEnd = options.entry;
    {
        std::vector<std::uint32_t> work{options.entry};
        while (!work.empty()) {
            const std::uint32_t s = work.back();
            work.pop_back();
            const Walk w = an.walk(s, startSet, an.limit());
            codeEnd = std::max(codeEnd, w.end);
            for (const std::uint32_t c : w.calls) {
                if (!an.inImage(c)) continue;
                if (addStart(c, StartEvidence::Call)) work.push_back(c);
            }
            for (const std::uint32_t c : w.tailJumps) {
                if (!an.inImage(c)) continue;
                if (addStart(c, StartEvidence::TailJump)) work.push_back(c);
            }
        }
    }

    // Extents of every start with the current start set; returns [start, end) per start.
    auto extents = [&] {
        std::map<std::uint32_t, Walk> out;
        for (const auto& [s, info] : starts) out.emplace(s, an.walk(s, startSet, codeEnd));
        return out;
    };

    // Boundary addresses: the end of a body, skipping zero padding words.
    auto boundaryAfter = [&](std::uint32_t end, std::uint32_t limit) {
        while (end < limit && an.inImage(end) && an.word(end) == 0) end += 4;
        return end;
    };

    // Accepts `c` as a new start when it lies on a function boundary, outside every claimed body,
    // and its own control flow is clean, stays out of other bodies and returns. Calls it makes are
    // added (and followed) as call evidence. `claimed` maps start -> end of every known body and
    // is updated on acceptance so later candidates in the same round see the new bodies.
    auto tryAccept = [&](std::uint32_t c, StartEvidence e, std::map<std::uint32_t, std::uint32_t>& claimed) {
        if (!an.inImage(c) || c >= codeEnd || startSet.count(c) != 0) return false;
        auto next = claimed.upper_bound(c);
        if (next != claimed.begin() && c < std::prev(next)->second) return false; // inside a known body
        const Walk w = an.walk(c, startSet, codeEnd);
        if (!w.clean || w.escapes) return false;
        // It must leave through a return, or through tail jumps that all land on known starts.
        const bool tailsKnown = !w.tailJumps.empty() &&
                                std::all_of(w.tailJumps.begin(), w.tailJumps.end(),
                                            [&](std::uint32_t t) { return startSet.count(t) != 0; });
        const std::uint32_t limit = next == claimed.end() ? codeEnd : next->first;
        if (w.end > limit) return false; // runs into the next known function
        // A `jr reg` that is not a recognized switch is taken as a tail call through a function
        // pointer (the only kind observed in this code). Without any exit (a never-returning
        // loop) the candidate must fill the whole uncovered stretch up to the next known
        // function, word for word.
        const bool fills = w.visited.size() == (w.end - c) / 4 && boundaryAfter(w.end, limit) == limit;
        if (!w.returns && !tailsKnown && w.unresolved == 0 && !fills) return false;
        addStart(c, e);
        claimed[c] = w.end;
        std::vector<std::pair<std::uint32_t, StartEvidence>> work;
        auto queue = [&work](const Walk& from) {
            for (const std::uint32_t t : from.calls) work.emplace_back(t, StartEvidence::Call);
            for (const std::uint32_t t : from.tailJumps) work.emplace_back(t, StartEvidence::TailJump);
        };
        queue(w);
        while (!work.empty()) {
            const auto [t, ev] = work.back();
            work.pop_back();
            if (!an.inImage(t) || t >= codeEnd) continue;
            if (addStart(t, ev)) {
                const Walk tw = an.walk(t, startSet, codeEnd);
                claimed[t] = std::max(claimed[t], tw.end);
                queue(tw);
            }
        }
        return true;
    };

    // Weaker evidence, applied in rounds until nothing changes. Within a round the stronger
    // kinds go first, so a start that several kinds would find carries the strongest label.
    for (;;) {
        bool changed = false;
        auto bodies = extents();
        // Tail jumps seen with the current start set are control-flow evidence: add them first.
        bool tails = false;
        for (const auto& [s, w] : bodies) {
            for (const std::uint32_t t : w.tailJumps) {
                if (an.inImage(t) && t < codeEnd && addStart(t, StartEvidence::TailJump)) tails = true;
            }
        }
        if (tails) continue;
        std::map<std::uint32_t, std::uint32_t> claimed;
        for (const auto& [s, w] : bodies) claimed[s] = w.end;
        std::set<std::uint32_t> boundaries;
        for (auto it = bodies.begin(); it != bodies.end(); ++it) {
            auto next = std::next(it);
            const std::uint32_t limit = next == bodies.end() ? codeEnd : next->first;
            boundaries.insert(boundaryAfter(it->second.end, limit));
        }
        if (options.useAddressConstants) {
            std::set<std::uint32_t> constants;
            for (const auto& [s, w] : bodies) constants.insert(w.constants.begin(), w.constants.end());
            for (const std::uint32_t c : constants) {
                if (boundaries.count(c) != 0 && tryAccept(c, StartEvidence::AddressConstant, claimed)) changed = true;
            }
        }
        if (options.useDataPointers) {
            for (std::uint32_t a = an.base(); a + 4 <= an.limit(); a += 4) {
                const std::uint32_t v = an.word(a);
                if (boundaries.count(v) != 0 && tryAccept(v, StartEvidence::DataPointer, claimed)) changed = true;
            }
        }
        if (options.useGaps) {
            for (const std::uint32_t b : boundaries) {
                if (tryAccept(b, StartEvidence::Gap, claimed)) changed = true;
            }
        }
        if (!changed) break;
    }

    // Final extents with the complete start set.
    Discovery d;
    d.codeEnd = codeEnd;
    std::map<std::uint32_t, std::uint32_t> callSites;
    const auto bodies = extents();
    for (const auto& [s, w] : bodies) {
        for (const std::uint32_t c : w.calls) ++callSites[c];
    }
    std::set<std::pair<std::uint32_t, std::uint32_t>> tableSeen;
    for (const auto& [s, w] : bodies) {
        DiscoveredFunction f;
        f.start = s;
        f.end = w.end;
        f.evidence = starts.at(s).evidence;
        f.callSites = callSites.count(s) != 0 ? callSites.at(s) : 0;
        f.returns = w.returns;
        f.clean = w.clean && !w.escapes;
        f.contiguous = w.visited.size() == (w.end - s) / 4 && !w.visited.empty() && w.visited.front() == s;
        f.unresolvedIndirectJumps = w.unresolved;
        d.functions.push_back(f);
        for (const auto& t : w.tables) {
            if (tableSeen.insert({t.jumpAddress, t.tableAddress}).second) d.jumpTables.push_back(t);
        }
    }
    std::sort(d.jumpTables.begin(), d.jumpTables.end(),
              [](const JumpTable& a, const JumpTable& b) { return a.jumpAddress < b.jumpAddress; });
    return d;
}

} // namespace p3fes::analysis
