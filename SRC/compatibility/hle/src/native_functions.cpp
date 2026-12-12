#include "p3fes/hle/native_functions.hpp"

#include <cstdlib>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace p3fes::hle {

namespace {

constexpr unsigned kV0 = 2, kGp = 28, kSp = 29, kFp = 30, kRa = 31;

std::string hex(std::uint64_t v, int digits = 8)
{
    char b[24];
    std::snprintf(b, sizeof b, "0x%0*llX", digits, static_cast<unsigned long long>(v));
    return b;
}

std::string gprText(const ee::GuestGpr& g) { return hex(g.ud[1], 16) + ":" + hex(g.ud[0], 16); }

// First difference of two equally long byte ranges outside [skipBegin, skipEnd), as an offset,
// and how many bytes differ in all; nothing if they are equal there.
struct Difference {
    std::size_t first = 0;
    std::size_t count = 0;
};
// P3FES_VERIFY_DETAIL=1: the first differing 32-bit words (native/original), for diagnosis.
std::string detailWords(const std::uint8_t* a, const std::uint8_t* b, std::size_t size, std::size_t first,
                        std::uint32_t base)
{
    static const bool on = std::getenv("P3FES_VERIFY_DETAIL") != nullptr;
    if (!on) return {};
    std::string out = " [";
    unsigned shown = 0;
    for (std::size_t i = first & ~std::size_t{3}; i + 4 <= size && shown < 24; i += 4) {
        std::uint32_t x, y;
        std::memcpy(&x, a + i, 4);
        std::memcpy(&y, b + i, 4);
        if (x == y) continue;
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s%08X:%08X/%08X", shown ? " " : "", static_cast<unsigned>(base + i), x, y);
        out += buf;
        ++shown;
    }
    return out + "]";
}

Difference compareBytes(const std::uint8_t* a, const std::uint8_t* b, std::size_t size, std::size_t skipBegin,
                        std::size_t skipEnd)
{
    Difference d;
    constexpr std::size_t kBlock = 4096;
    for (std::size_t block = 0; block < size; block += kBlock) {
        const std::size_t end = std::min(size, block + kBlock);
        if (std::memcmp(a + block, b + block, end - block) == 0) continue;
        for (std::size_t i = block; i < end; ++i) {
            if (i >= skipBegin && i < skipEnd) continue;
            if (a[i] != b[i]) {
                if (d.count == 0) d.first = i;
                ++d.count;
            }
        }
    }
    return d;
}

} // namespace

NativeFunctions::NativeFunctions(NativeMode mode, VerifyPolicy policy, GuestExecutor executor,
                                 std::function<void(const std::string&)> log)
    : mode_(mode), policy_(policy), executor_(std::move(executor)), log_(std::move(log))
{
}

void NativeFunctions::add(NativeFunction f)
{
    if ((f.address & 3u) != 0) throw std::invalid_argument("native function address not word aligned: " + f.name);
    if (!f.body) throw std::invalid_argument("native function without a body: " + f.name);
    const std::uint32_t a = f.address;
    if (!functions_.emplace(a, Entry{std::move(f), {}}).second)
        throw std::invalid_argument("native function added twice at " + hex(a));
}

void NativeFunctions::bind(FunctionHooks& hooks)
{
    if (mode_ == NativeMode::Off) return;
    for (auto& [address, entry] : functions_) {
        Entry* e = &entry;
        hooks.add(address, "native " + e->function.name,
                  [this, e](ee::EEState& s, runtime::GuestMemory& m) { return invoke(*e, s, m); });
    }
}

const NativeFunctionStats* NativeFunctions::stats(std::uint32_t address) const
{
    const auto it = functions_.find(address);
    return it == functions_.end() ? nullptr : &it->second.stats;
}

std::uint64_t NativeFunctions::totalMismatches() const noexcept
{
    std::uint64_t n = 0;
    for (const auto& [a, e] : functions_) n += e.stats.mismatches;
    return n;
}

std::vector<std::string> NativeFunctions::report() const
{
    std::vector<std::string> lines;
    for (const auto& [a, e] : functions_) {
        const auto& s = e.stats;
        if (s.calls == 0) continue;
        std::string l = hex(a) + " " + e.function.name + ": " + std::to_string(s.calls) + " calls";
        if (mode_ == NativeMode::Native) l += ", " + std::to_string(s.nativeRuns) + " native";
        if (mode_ == NativeMode::Verify) {
            l += ", " + std::to_string(s.verified) + " verified, " + std::to_string(s.mismatches) + " mismatches, " +
                 std::to_string(s.skipped) + " skipped";
            if (!s.firstMismatch.empty()) l += " (first mismatch: " + s.firstMismatch + ")";
            if (!s.lastSkip.empty()) l += " (last skip: " + s.lastSkip + ")";
        }
        lines.push_back(std::move(l));
    }
    return lines;
}

bool NativeFunctions::sampled(std::uint64_t call) const noexcept
{
    return call <= policy_.firstCalls || (policy_.every != 0 && call % policy_.every == 0);
}

HookOutcome NativeFunctions::invoke(Entry& e, ee::EEState& state, runtime::GuestMemory& memory)
{
    // Inside a verification: the original code is being measured, so every native function stays
    // out of its way; while the C++ side runs, the native functions it reaches run natively.
    if (phase_ == Phase::Reference) return HookOutcome::declined();
    if (phase_ == Phase::Shadow) return runNative(e, state, memory, GuestRunKind::ShadowCall);

    ++e.stats.calls;
    if (mode_ == NativeMode::Native) {
        ++e.stats.nativeRuns;
        return runNative(e, state, memory, GuestRunKind::NativeCall);
    }
    if (!sampled(e.stats.calls)) return HookOutcome::declined();
    return verify(e, state, memory);
}

HookOutcome NativeFunctions::runNative(Entry& e, ee::EEState& state, runtime::GuestMemory& memory, GuestRunKind calls)
{
    GuestRunner runner = [this, calls](ee::EEState& s, std::uint32_t ret) { return executor_(s, ret, calls); };
    Guest guest(state, memory, std::move(runner));
    try {
        e.function.body(guest);
    } catch (const GuestCallFailed& ex) {
        if (calls == GuestRunKind::ShadowCall) throw; // the verification is abandoned, see verify()
        return HookOutcome::stop(e.function.name + ": guest call failed: " + ex.what());
    }
    return HookOutcome::returned();
}

void NativeFunctions::restoreMemory(runtime::GuestMemory& memory) const
{
    std::memcpy(memory.rdram().data(), entryRam_.data(), entryRam_.size());
    std::memcpy(memory.scratchpad().data(), entrySpr_.data(), entrySpr_.size());
}

HookOutcome NativeFunctions::verify(Entry& e, ee::EEState& state, runtime::GuestMemory& memory)
{
    const auto ram = memory.rdram();
    const auto spr = memory.scratchpad();
    entryRam_.assign(ram.begin(), ram.end());
    entrySpr_.assign(spr.begin(), spr.end());
    const ee::EEState entry = state;
    const std::uint32_t returnAddress = entry.r(kRa).u32(0);

    auto skip = [&](std::string why) {
        restoreMemory(memory);
        state = entry;
        phase_ = Phase::Idle;
        ++e.stats.skipped;
        e.stats.lastSkip = std::move(why);
        return HookOutcome::declined();
    };

    // 1. The C++, on a copy of the registers and on live memory (put back afterwards).
    ee::EEState shadow = entry;
    phase_ = Phase::Shadow;
    try {
        Guest guest(shadow, memory, [this](ee::EEState& s, std::uint32_t ret) {
            return executor_(s, ret, GuestRunKind::ShadowCall);
        });
        e.function.body(guest);
    } catch (const GuestCallFailed& ex) {
        return skip(std::string("native side: ") + ex.what());
    } catch (const std::exception& ex) {
        return skip(std::string("native side: ") + ex.what());
    }
    nativeRam_.assign(ram.begin(), ram.end());
    nativeSpr_.assign(spr.begin(), spr.end());
    restoreMemory(memory);

    // 2. The original code, from the same state, to the function's return.
    phase_ = Phase::Reference;
    std::string why;
    try {
        why = executor_(state, returnAddress, GuestRunKind::Reference);
    } catch (const std::exception& ex) {
        why = ex.what();
    }
    phase_ = Phase::Idle;
    if (!why.empty()) return skip("original side: " + why);

    // 3. Compare what the caller can see.
    ++e.stats.verified;
    std::string diff;
    auto note = [&](const std::string& what) {
        if (!diff.empty()) diff += "; ";
        diff += what;
    };
    if (e.function.returnsFloat) {
        if (shadow.fpu.fpr[0] != state.fpu.fpr[0])
            note("$f0 native " + hex(shadow.fpu.fpr[0]) + " original " + hex(state.fpu.fpr[0]));
    } else if (e.function.returnsValue && shadow.r(kV0).u64(0) != state.r(kV0).u64(0))
        note("v0 native " + hex(shadow.r(kV0).u64(0), 16) + " original " + hex(state.r(kV0).u64(0), 16));
    for (unsigned r : {16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u, kGp, kSp, kFp, kRa})
        if (shadow.r(r) != state.r(r))
            note("$" + std::to_string(r) + " native " + gprText(shadow.r(r)) + " original " + gprText(state.r(r)));
    for (unsigned f = 20; f < 32; ++f)
        if (shadow.fpu.fpr[f] != state.fpu.fpr[f])
            note("$f" + std::to_string(f) + " native " + hex(shadow.fpu.fpr[f]) + " original " + hex(state.fpu.fpr[f]));

    // The callee's stack frame lies below the caller's $sp: dead once it returns.
    const std::uint32_t sp = entry.r(kSp).u32(0);
    std::size_t deadBegin = 0, deadEnd = 0;
    if (sp < ram.size()) {
        deadEnd = sp;
        deadBegin = sp > policy_.deadStackBytes ? sp - policy_.deadStackBytes : 0;
    }
    const auto ramDiff = compareBytes(nativeRam_.data(), ram.data(), ram.size(), deadBegin, deadEnd);
    if (ramDiff.count != 0) {
        const auto o = ramDiff.first;
        note(std::to_string(ramDiff.count) + " RAM bytes differ, first at " + hex(o) + " (native " +
             hex(nativeRam_[o], 2) + " original " + hex(ram[o], 2) + ")" +
             detailWords(nativeRam_.data(), ram.data(), ram.size(), o, 0));
    }
    std::size_t sprDeadBegin = 0, sprDeadEnd = 0;
    if (sp >= runtime::kScratchpadBase && sp - runtime::kScratchpadBase <= spr.size()) {
        sprDeadEnd = sp - runtime::kScratchpadBase;
        sprDeadBegin = sprDeadEnd > policy_.deadStackBytes ? sprDeadEnd - policy_.deadStackBytes : 0;
    }
    const auto sprDiff = compareBytes(nativeSpr_.data(), spr.data(), spr.size(), sprDeadBegin, sprDeadEnd);
    if (sprDiff.count != 0)
        note(std::to_string(sprDiff.count) + " scratchpad bytes differ, first at " +
             hex(runtime::kScratchpadBase + sprDiff.first) +
             detailWords(nativeSpr_.data(), spr.data(), spr.size(), sprDiff.first, runtime::kScratchpadBase));

    if (diff.empty()) return HookOutcome::resumed();

    ++e.stats.mismatches;
    const std::string args = "sp " + hex(sp) + ", a0-a3 " + hex(entry.r(4).u32(0)) + " " + hex(entry.r(5).u32(0)) + " " +
                             hex(entry.r(6).u32(0)) + " " + hex(entry.r(7).u32(0)) + ", called from " +
                             hex(returnAddress) + " at instruction " + std::to_string(entry.retired);
    if (e.stats.firstMismatch.empty()) e.stats.firstMismatch = diff + " (" + args + ")";
    if (log_ && e.stats.mismatches <= 5) log_("native " + e.function.name + " MISMATCH: " + diff + " (" + args + ")");
    if (policy_.stopOnMismatch) return HookOutcome::stop("verification mismatch: " + diff + " (" + args + ")");
    return HookOutcome::resumed();
}

} // namespace p3fes::hle
