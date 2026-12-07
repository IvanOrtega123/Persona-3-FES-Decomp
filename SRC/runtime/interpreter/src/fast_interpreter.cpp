// Fast interpreter: decode cache, slices and the fast path (see fast_interpreter.hpp and
// docs/interpreter.md, "Fast interpreter"). Every operation on the fast path must produce exactly
// what Interpreter::execute() produces; tests/test_fast.cpp runs both side by side.
#include "p3fes/interp/fast_interpreter.hpp"

#include <cstring>

#if defined(_MSC_VER)
#define P3FES_FORCE_INLINE __forceinline
#else
#define P3FES_FORCE_INLINE inline __attribute__((always_inline))
#endif

namespace p3fes::interp {

using mips::Op;

namespace {

constexpr std::uint8_t kMem = 1u << 0;    // load or store: check the address for MMIO first
constexpr std::uint8_t kEffect = 1u << 1; // the slice ends after it (COP0, ctc2, vcallms)
constexpr std::uint8_t kFast = 1u << 2;   // has a case in FastInterpreter::fastStep
constexpr std::uint8_t kSlotOp = 1u << 3; // has a delay slot (the reference path stops it inside one)
constexpr std::uint8_t kLikelyOp = 1u << 4; // branch-likely

bool fastOp(Op op) noexcept
{
    switch (op) {
    case Op::Sll: case Op::Srl: case Op::Sra: case Op::Sllv: case Op::Srlv: case Op::Srav:
    case Op::Dsll: case Op::Dsrl: case Op::Dsra: case Op::Dsll32: case Op::Dsrl32: case Op::Dsra32:
    case Op::Dsllv: case Op::Dsrlv: case Op::Dsrav:
    case Op::Addu: case Op::Addiu: case Op::Subu: case Op::Daddu: case Op::Daddiu: case Op::Dsubu:
    case Op::And: case Op::Or: case Op::Xor: case Op::Nor: case Op::Andi: case Op::Ori: case Op::Xori: case Op::Lui:
    case Op::Slt: case Op::Sltu: case Op::Slti: case Op::Sltiu: case Op::Movz: case Op::Movn:
    case Op::Mfhi: case Op::Mflo: case Op::Mult: case Op::Multu:
    case Op::Beq: case Op::Beql: case Op::Bne: case Op::Bnel: case Op::Blez: case Op::Blezl:
    case Op::Bgtz: case Op::Bgtzl: case Op::Bltz: case Op::Bltzl: case Op::Bgez: case Op::Bgezl:
    case Op::J: case Op::Jal: case Op::Jr: case Op::Jalr:
    case Op::Lb: case Op::Lbu: case Op::Lh: case Op::Lhu: case Op::Lw: case Op::Lwu: case Op::Ld: case Op::Lq:
    case Op::Sb: case Op::Sh: case Op::Sw: case Op::Sd: case Op::Sq:
    case Op::Sync: case Op::Pref:
    case Op::Pand: case Op::Por: case Op::Pxor: case Op::Pnor: case Op::Pcpyld: case Op::Pcpyud:
    case Op::Lwc1: case Op::Swc1: case Op::Mfc1: case Op::Mtc1: case Op::MovS:
    case Op::Bc1f: case Op::Bc1t: case Op::Bc1fl: case Op::Bc1tl:
        return true;
    default:
        return false;
    }
}

std::uint8_t classify(const mips::Instruction& insn) noexcept
{
    const std::uint32_t flags = insn.flags();
    std::uint8_t kind = 0;
    if ((flags & (mips::kLoad | mips::kStore)) != 0) kind |= kMem;
    // mfc0 and cache are COP0 operations that change nothing outside the EE core (no caches are
    // modelled), so they need not end a slice.
    const bool cop0Effect = (flags & mips::kCop0) != 0 && insn.op != Op::Mfc0 && insn.op != Op::Cache;
    if (cop0Effect || insn.op == Op::Ctc2 || insn.op == Op::Vcallms || insn.op == Op::Vcallmsr) kind |= kEffect;
    if (fastOp(insn.op)) kind |= kFast;
    if ((flags & mips::kDelaySlot) != 0) kind |= kSlotOp;
    if ((flags & mips::kLikely) != 0) kind |= kLikelyOp;
    return kind;
}

constexpr std::uint64_t sext32(std::uint32_t v) noexcept
{
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(v)));
}

bool isMmio(std::uint32_t vaddr) noexcept
{
    if (vaddr < runtime::kRdramSize) return false; // the common case: kuseg RDRAM
    return runtime::translate(vaddr).region == runtime::Region::Mmio;
}

} // namespace

// --- CodeCache --------------------------------------------------------------------------------

CodeCache::CodeCache(runtime::GuestMemory& memory)
    : memory_(memory), rdram_(memory.rdram().data()), pages_(kPages), stops_(runtime::kRdramSize / 128u, 0u)
{
}

CodeCache::~CodeCache() = default;

void CodeCache::addStop(std::uint32_t address)
{
    if (address >= runtime::kRdramSize) return;
    stops_[address >> 7] |= 1u << ((address >> 2) & 31u);
}

void CodeCache::removeStop(std::uint32_t address)
{
    if (address >= runtime::kRdramSize) return;
    stops_[address >> 7] &= ~(1u << ((address >> 2) & 31u));
}

const CodeCache::Entry& CodeCache::refill(std::uint32_t pc, std::uint32_t word)
{
    const std::uint32_t pageIndex = pc / (kPageWords * 4u);
    const std::uint32_t slot = (pc / 4u) % kPageWords;
    auto& page = pages_[pageIndex];
    if (!page) {
        page = std::make_unique<Page>();
        ++stats_.pages;
    }
    Entry& e = page->entries[slot];
    if (page->valid[slot]) {
        if (e.insn.word == word) return e;
        ++stats_.invalidations;
    } else {
        ++stats_.decodes;
        page->valid[slot] = true;
    }
    e.insn = mips::decode(word, pc);
    e.kind = classify(e.insn);
    return e;
}

// --- FastInterpreter ----------------------------------------------------------------------------

FastInterpreter::FastInterpreter(ee::EEState& state, runtime::GuestMemory& memory, CodeCache& cache, Environment env,
                                 Options options)
    : s_(state), memory_(memory), cache_(cache), ref_(state, memory, std::move(env), options),
      rdram_(memory.rdram().data()), scratchpad_(memory.scratchpad().data())
{
}

FastInterpreter::Slice FastInterpreter::run(std::uint64_t budget)
{
    Slice slice;
    if (budget == 0) budget = 1;
    ee::EEState& s = s_;
    std::uint64_t executed = 0;
    std::uint64_t fast = 0;
    std::uint32_t lastPc = 0;
    Op lastOp = Op::Invalid;
    bool lastFast = false;
    for (;;) {
        const std::uint32_t pc = s.pc;
        if (pc >= runtime::kRdramSize || (pc & 3u) != 0) {
            if (executed != 0) {
                slice.end = SliceEnd::OutsideCache;
                break;
            }
            // Outside the cache: one reference step per slice (it also raises fetch faults).
            ++slow_;
            slice.result = ref_.step();
            slice.executed = 1;
            slice.end = slice.result.ok() ? SliceEnd::AfterEffect : SliceEnd::Stopped;
            return slice;
        }
        if (executed != 0) {
            if (executed >= budget) {
                slice.end = SliceEnd::Budget;
                break;
            }
            if (cache_.isStop(pc) || (extraStop_ && *extraStop_ == pc && s.inDelaySlot == 0)) {
                slice.end = SliceEnd::Stop;
                break;
            }
        }
        const CodeCache::Entry& e = cache_.lookup(pc);
        const mips::Instruction& i = e.insn;
        bool effect = (e.kind & kEffect) != 0;
        if ((e.kind & kMem) != 0) {
            const std::uint32_t addr = static_cast<std::uint32_t>(s.gpr[i.rs].ud[0]) + static_cast<std::uint32_t>(i.simm);
            if (addr >= runtime::kRdramSize && (isMmio(addr) || isMmio(addr & ~15u))) {
                if (executed != 0) {
                    slice.end = SliceEnd::BeforeMmio;
                    break;
                }
                effect = true;
            }
        }
        if (executed != 0 && tracePos_ != nullptr) trace_[(*tracePos_)++ & (trace_.size() - 1)] = pc;
        ++executed;
        if (!effect && (e.kind & kFast) != 0 && ((e.kind & kSlotOp) == 0 || s.inDelaySlot == 0) && fastStep(i, e.kind)) {
            ++fast;
            lastPc = pc;
            lastOp = i.op;
            lastFast = true;
            continue;
        }
        ++slow_;
        slice.result = ref_.execute(i);
        lastFast = false;
        if (!slice.result.ok()) {
            slice.end = SliceEnd::Stopped;
            break;
        }
        if (effect) {
            slice.end = SliceEnd::AfterEffect;
            break;
        }
    }
    fast_ += fast;
    slice.executed = executed;
    if (lastFast) {
        slice.result = StepResult{};
        slice.result.pc = lastPc;
        slice.result.op = lastOp;
    }
    return slice;
}

// The fast path. Returns false, having changed nothing, when the instruction needs the reference
// path (a misaligned or non-RAM access); otherwise it has executed it exactly as
// Interpreter::execute() would.
P3FES_FORCE_INLINE bool FastInterpreter::fastStep(const mips::Instruction& i, std::uint8_t kind)
{
    ee::EEState& s = s_;
    const std::uint32_t pc = s.pc;
    ee::GuestGpr* g = s.gpr;
    const std::uint64_t a = g[i.rs].ud[0];
    const std::uint64_t b = g[i.rt].ud[0];
    const auto rs32 = static_cast<std::uint32_t>(a);
    const auto rt32 = static_cast<std::uint32_t>(b);
    const auto sa = static_cast<std::uint32_t>(i.sa);
    const auto imm = static_cast<std::uint64_t>(static_cast<std::int64_t>(i.simm));
    const std::uint32_t addr = rs32 + static_cast<std::uint32_t>(i.simm);
    auto& rd = g[i.rd].ud[0];
    auto& rt = g[i.rt].ud[0];

    // Control flow after the instruction (mirrors Interpreter::execute).
    enum class Flow : std::uint8_t { Next, Taken, NotTaken, LikelyNotTaken } flow = Flow::Next;
    std::uint32_t target = 0;
    auto branch = [&](bool taken) {
        target = pc + 4u + (static_cast<std::uint32_t>(i.simm) << 2);
        flow = taken ? Flow::Taken : ((kind & kLikelyOp) != 0 ? Flow::LikelyNotTaken : Flow::NotTaken);
    };
    // Host pointer for a RAM access of `size` bytes, or nullptr (misaligned, MMIO, unmapped: the
    // reference path raises the exception or talks to the device).
    auto ram = [&](std::uint32_t va, std::uint32_t size) -> std::uint8_t* {
        if ((va & (size - 1u)) != 0) return nullptr;
        if (va < runtime::kRdramSize) return rdram_ + va;
        const runtime::Translation t = runtime::translate(va);
        if (t.region == runtime::Region::Rdram) return rdram_ + t.offset;
        if (t.region == runtime::Region::Scratchpad) return scratchpad_ + t.offset;
        return nullptr;
    };

    switch (i.op) {
    case Op::Sll: rd = sext32(rt32 << sa); break;
    case Op::Srl: rd = sext32(rt32 >> sa); break;
    case Op::Sra: rd = sext32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rt32) >> sa)); break;
    case Op::Sllv: rd = sext32(rt32 << (rs32 & 31u)); break;
    case Op::Srlv: rd = sext32(rt32 >> (rs32 & 31u)); break;
    case Op::Srav: rd = sext32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rt32) >> (rs32 & 31u))); break;
    case Op::Dsll: rd = b << sa; break;
    case Op::Dsrl: rd = b >> sa; break;
    case Op::Dsra: rd = static_cast<std::uint64_t>(static_cast<std::int64_t>(b) >> sa); break;
    case Op::Dsll32: rd = b << (sa + 32u); break;
    case Op::Dsrl32: rd = b >> (sa + 32u); break;
    case Op::Dsra32: rd = static_cast<std::uint64_t>(static_cast<std::int64_t>(b) >> (sa + 32u)); break;
    case Op::Dsllv: rd = b << (a & 63u); break;
    case Op::Dsrlv: rd = b >> (a & 63u); break;
    case Op::Dsrav: rd = static_cast<std::uint64_t>(static_cast<std::int64_t>(b) >> (a & 63u)); break;

    case Op::Addu: rd = sext32(rs32 + rt32); break;
    case Op::Addiu: rt = sext32(rs32 + static_cast<std::uint32_t>(i.simm)); break;
    case Op::Subu: rd = sext32(rs32 - rt32); break;
    case Op::Daddu: rd = a + b; break;
    case Op::Daddiu: rt = a + imm; break;
    case Op::Dsubu: rd = a - b; break;

    case Op::And: rd = a & b; break;
    case Op::Or: rd = a | b; break;
    case Op::Xor: rd = a ^ b; break;
    case Op::Nor: rd = ~(a | b); break;
    case Op::Andi: rt = a & i.uimm; break;
    case Op::Ori: rt = a | i.uimm; break;
    case Op::Xori: rt = a ^ i.uimm; break;
    case Op::Lui: rt = sext32(i.uimm << 16); break;
    case Op::Slt: rd = static_cast<std::int64_t>(a) < static_cast<std::int64_t>(b) ? 1u : 0u; break;
    case Op::Sltu: rd = a < b ? 1u : 0u; break;
    case Op::Slti: rt = static_cast<std::int64_t>(a) < static_cast<std::int64_t>(i.simm) ? 1u : 0u; break;
    case Op::Sltiu: rt = a < imm ? 1u : 0u; break;
    case Op::Movz: if (b == 0) rd = a; break;
    case Op::Movn: if (b != 0) rd = a; break;

    case Op::Mfhi: rd = s.hi.ud[0]; break;
    case Op::Mflo: rd = s.lo.ud[0]; break;
    case Op::Mult: case Op::Multu: {
        const std::uint64_t product =
            i.op == Op::Multu ? std::uint64_t{rs32} * std::uint64_t{rt32}
                              : static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(rs32)) *
                                                           static_cast<std::int64_t>(static_cast<std::int32_t>(rt32)));
        s.lo.ud[0] = sext32(static_cast<std::uint32_t>(product));
        s.hi.ud[0] = sext32(static_cast<std::uint32_t>(product >> 32));
        rd = s.lo.ud[0];
        break;
    }

    case Op::Pand: g[i.rd].ud[0] = a & b; g[i.rd].ud[1] = g[i.rs].ud[1] & g[i.rt].ud[1]; break;
    case Op::Por: g[i.rd].ud[0] = a | b; g[i.rd].ud[1] = g[i.rs].ud[1] | g[i.rt].ud[1]; break;
    case Op::Pxor: g[i.rd].ud[0] = a ^ b; g[i.rd].ud[1] = g[i.rs].ud[1] ^ g[i.rt].ud[1]; break;
    case Op::Pnor: g[i.rd].ud[0] = ~(a | b); g[i.rd].ud[1] = ~(g[i.rs].ud[1] | g[i.rt].ud[1]); break;
    case Op::Pcpyld: { const std::uint64_t lo = b, hi = a; g[i.rd].ud[0] = lo; g[i.rd].ud[1] = hi; break; }
    case Op::Pcpyud: {
        const std::uint64_t lo = g[i.rs].ud[1], hi = g[i.rt].ud[1];
        g[i.rd].ud[0] = lo;
        g[i.rd].ud[1] = hi;
        break;
    }

    case Op::Beq: case Op::Beql: branch(a == b); break;
    case Op::Bne: case Op::Bnel: branch(a != b); break;
    case Op::Blez: case Op::Blezl: branch(static_cast<std::int64_t>(a) <= 0); break;
    case Op::Bgtz: case Op::Bgtzl: branch(static_cast<std::int64_t>(a) > 0); break;
    case Op::Bltz: case Op::Bltzl: branch(static_cast<std::int64_t>(a) < 0); break;
    case Op::Bgez: case Op::Bgezl: branch(static_cast<std::int64_t>(a) >= 0); break;
    case Op::J: flow = Flow::Taken; target = ((pc + 4u) & 0xF0000000u) | ((i.word & 0x03FFFFFFu) << 2); break;
    case Op::Jal:
        g[31].ud[0] = pc + 8u;
        flow = Flow::Taken;
        target = ((pc + 4u) & 0xF0000000u) | ((i.word & 0x03FFFFFFu) << 2);
        break;
    case Op::Jr: flow = Flow::Taken; target = rs32; break;
    case Op::Jalr: flow = Flow::Taken; target = rs32; rd = pc + 8u; break;

    case Op::Lb: { const auto* p = ram(addr, 1); if (!p) return false; rt = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int8_t>(*p))); break; }
    case Op::Lbu: { const auto* p = ram(addr, 1); if (!p) return false; rt = *p; break; }
    case Op::Lh: { const auto* p = ram(addr, 2); if (!p) return false; std::int16_t v; std::memcpy(&v, p, 2); rt = static_cast<std::uint64_t>(static_cast<std::int64_t>(v)); break; }
    case Op::Lhu: { const auto* p = ram(addr, 2); if (!p) return false; std::uint16_t v; std::memcpy(&v, p, 2); rt = v; break; }
    case Op::Lw: { const auto* p = ram(addr, 4); if (!p) return false; std::uint32_t v; std::memcpy(&v, p, 4); rt = sext32(v); break; }
    case Op::Lwu: { const auto* p = ram(addr, 4); if (!p) return false; std::uint32_t v; std::memcpy(&v, p, 4); rt = v; break; }
    case Op::Ld: { const auto* p = ram(addr, 8); if (!p) return false; std::uint64_t v; std::memcpy(&v, p, 8); rt = v; break; }
    case Op::Lq: { const auto* p = ram(addr & ~15u, 16); if (!p) return false; std::memcpy(g[i.rt].ud, p, 16); break; }
    case Op::Sb: { auto* p = ram(addr, 1); if (!p) return false; *p = static_cast<std::uint8_t>(b); break; }
    case Op::Sh: { auto* p = ram(addr, 2); if (!p) return false; const auto v = static_cast<std::uint16_t>(b); std::memcpy(p, &v, 2); break; }
    case Op::Sw: { auto* p = ram(addr, 4); if (!p) return false; const auto v = static_cast<std::uint32_t>(b); std::memcpy(p, &v, 4); break; }
    case Op::Sd: { auto* p = ram(addr, 8); if (!p) return false; std::memcpy(p, &b, 8); break; }
    case Op::Sq: { auto* p = ram(addr & ~15u, 16); if (!p) return false; std::memcpy(p, g[i.rt].ud, 16); break; }

    case Op::Sync: case Op::Pref: break;

    // COP1 transfers and branches; the reference path raises "coprocessor unusable" without CU1.
    case Op::Lwc1: case Op::Swc1: case Op::Mfc1: case Op::Mtc1: case Op::MovS:
    case Op::Bc1f: case Op::Bc1t: case Op::Bc1fl: case Op::Bc1tl: {
        if ((s.cop0[ee::Cop0Reg::Status] & ee::status::CU1) == 0) return false;
        ee::FpuState& f = s.fpu;
        switch (i.op) {
        case Op::Lwc1: { const auto* p = ram(addr, 4); if (!p) return false; std::memcpy(&f.fpr[i.rt], p, 4); break; }
        case Op::Swc1: { auto* p = ram(addr, 4); if (!p) return false; std::memcpy(p, &f.fpr[i.rt], 4); break; }
        case Op::Mfc1: rt = sext32(f.fpr[i.rd]); break;
        case Op::Mtc1: f.fpr[i.rd] = rt32; break;
        case Op::MovS: f.fpr[i.sa] = f.fpr[i.rd]; break;
        case Op::Bc1f: case Op::Bc1fl: branch((f.fcr31 & ee::fcr31::C) == 0); break;
        default: branch((f.fcr31 & ee::fcr31::C) != 0); break;
        }
        break;
    }

    default:
        return false;
    }

    switch (flow) {
    case Flow::Next:
        s.pc = s.nextPc;
        s.nextPc = s.pc + 4u;
        s.inDelaySlot = 0;
        break;
    case Flow::Taken:
        s.pc = pc + 4u;
        s.nextPc = target;
        s.inDelaySlot = 1;
        break;
    case Flow::NotTaken:
        s.pc = pc + 4u;
        s.nextPc = pc + 8u;
        s.inDelaySlot = 1;
        break;
    case Flow::LikelyNotTaken:
        s.pc = pc + 8u;
        s.nextPc = pc + 12u;
        s.inDelaySlot = 0;
        break;
    }
    s.gpr[0] = ee::GuestGpr{}; // the fast path writes no other hardwired register
    ++s.retired;
    s.exitReason = static_cast<std::uint32_t>(StopReason::None);
    return true;
}

} // namespace p3fes::interp
