// Reference interpreter: control flow, integer, memory, COP0, FPU and MMI semantics.
// VU0 macro-mode (COP2) semantics live in vu0_macro.cpp. Semantics, sources and open questions are
// documented per instruction group in docs/interpreter.md.
#include "p3fes/interp/interpreter.hpp"

#include "detail.hpp"
#include "p3fes/interp/ps2_float.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <limits>

namespace p3fes::interp {

using ee::ExcCode;
using ee::GuestGpr;
using mips::Op;

namespace detail {

Outcome Outcome::fault(ExcCode code, std::uint32_t badVAddr, const char* detail) noexcept
{
    Outcome o;
    o.stop = StopReason::Exception;
    o.exception = code;
    o.badVAddr = badVAddr;
    o.detail = detail;
    return o;
}

Outcome Outcome::copUnusable(unsigned coprocessor) noexcept
{
    Outcome o = fault(ExcCode::CpU, 0, "coprocessor unusable");
    o.coprocessor = coprocessor;
    return o;
}

Outcome Outcome::unimplemented(const char* detail) noexcept
{
    Outcome o;
    o.stop = StopReason::Unimplemented;
    o.detail = detail;
    return o;
}

Outcome Outcome::branch(bool taken, bool likely, std::uint32_t target) noexcept
{
    Outcome o;
    o.flow = taken ? Flow::BranchTaken : (likely ? Flow::LikelyNotTaken : Flow::BranchNotTaken);
    o.target = target;
    return o;
}

// --- Memory -------------------------------------------------------------------------------------

namespace {

Outcome memoryFault(runtime::FaultKind kind, bool store, std::uint32_t vaddr) noexcept
{
    if (kind == runtime::FaultKind::Misaligned) {
        return Outcome::fault(store ? ExcCode::AdES : ExcCode::AdEL, vaddr, "misaligned access");
    }
    // The fixed memory model has no TLB; an unmapped address is reported as a TLB miss, which is
    // what the EE raises for an unmapped kuseg address (docs/guest-memory.md).
    return Outcome::fault(store ? ExcCode::TLBS : ExcCode::TLBL, vaddr, "unmapped address");
}

} // namespace

Outcome Bus::read(std::uint32_t vaddr, unsigned size, std::uint64_t& out) noexcept
{
    if ((vaddr & (size - 1u)) != 0) {
        return Outcome::fault(ExcCode::AdEL, vaddr, "misaligned load");
    }
    runtime::AccessResult r;
    switch (size) {
    case 1: { std::uint8_t v = 0; r = memory.read8(vaddr, &v); out = v; break; }
    case 2: { std::uint16_t v = 0; r = memory.read16(vaddr, &v); out = v; break; }
    case 4: { std::uint32_t v = 0; r = memory.read32(vaddr, &v); out = v; break; }
    default: { std::uint64_t v = 0; r = memory.read64(vaddr, &v); out = v; break; }
    }
    return r.ok() ? Outcome{} : memoryFault(r.fault, false, vaddr);
}

Outcome Bus::write(std::uint32_t vaddr, unsigned size, std::uint64_t value) noexcept
{
    if ((vaddr & (size - 1u)) != 0) {
        return Outcome::fault(ExcCode::AdES, vaddr, "misaligned store");
    }
    runtime::AccessResult r;
    switch (size) {
    case 1: r = memory.write8(vaddr, static_cast<std::uint8_t>(value)); break;
    case 2: r = memory.write16(vaddr, static_cast<std::uint16_t>(value)); break;
    case 4: r = memory.write32(vaddr, static_cast<std::uint32_t>(value)); break;
    default: r = memory.write64(vaddr, value); break;
    }
    return r.ok() ? Outcome{} : memoryFault(r.fault, true, vaddr);
}

Outcome Bus::read128(std::uint32_t vaddr, runtime::U128& out) noexcept
{
    const runtime::AccessResult r = memory.read128(vaddr, &out);
    return r.ok() ? Outcome{} : memoryFault(r.fault, false, vaddr);
}

Outcome Bus::write128(std::uint32_t vaddr, const runtime::U128& value) noexcept
{
    const runtime::AccessResult r = memory.write128(vaddr, value);
    return r.ok() ? Outcome{} : memoryFault(r.fault, true, vaddr);
}

} // namespace detail

namespace {

using detail::Bus;
using detail::Flow;
using detail::Outcome;

constexpr std::uint64_t sext32(std::uint32_t v) noexcept
{
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(v)));
}
constexpr std::uint64_t sext32(std::uint64_t v) noexcept { return sext32(static_cast<std::uint32_t>(v)); }

// Lane views of a 128-bit register (little-endian lane order = EEState storage order).
template <typename T>
using Lanes = std::array<T, 16 / sizeof(T)>;

template <typename T>
Lanes<T> lanes(const GuestGpr& g) noexcept
{
    Lanes<T> out{};
    std::memcpy(out.data(), g.ud, 16);
    return out;
}

template <typename T>
GuestGpr pack(const Lanes<T>& in) noexcept
{
    GuestGpr g;
    std::memcpy(g.ud, in.data(), 16);
    return g;
}

template <typename T, typename Fn>
GuestGpr lanewise(const GuestGpr& a, const GuestGpr& b, Fn fn) noexcept
{
    const Lanes<T> x = lanes<T>(a);
    const Lanes<T> y = lanes<T>(b);
    Lanes<T> r{};
    for (std::size_t i = 0; i < r.size(); ++i) {
        r[i] = static_cast<T>(fn(x[i], y[i]));
    }
    return pack<T>(r);
}

template <typename T, typename Fn>
GuestGpr lanewise1(const GuestGpr& a, Fn fn) noexcept
{
    const Lanes<T> x = lanes<T>(a);
    Lanes<T> r{};
    for (std::size_t i = 0; i < r.size(); ++i) {
        r[i] = static_cast<T>(fn(x[i]));
    }
    return pack<T>(r);
}

template <typename T, typename Wide>
T saturate(Wide v) noexcept
{
    constexpr auto lo = static_cast<Wide>(std::numeric_limits<T>::min());
    constexpr auto hi = static_cast<Wide>(std::numeric_limits<T>::max());
    return static_cast<T>(v < lo ? lo : (v > hi ? hi : v));
}

// 32-bit signed division with the R5900 results for the cases C++ leaves undefined (values from
// PCSX2's interpreter; docs/interpreter.md "Division").
void divide32(std::int32_t n, std::int32_t d, std::uint32_t& quot, std::uint32_t& rem) noexcept
{
    if (d == 0) {
        quot = n < 0 ? 1u : 0xFFFFFFFFu;
        rem = static_cast<std::uint32_t>(n);
    } else if (n == std::numeric_limits<std::int32_t>::min() && d == -1) {
        quot = 0x80000000u;
        rem = 0;
    } else {
        quot = static_cast<std::uint32_t>(n / d);
        rem = static_cast<std::uint32_t>(n % d);
    }
}

void divideU32(std::uint32_t n, std::uint32_t d, std::uint32_t& quot, std::uint32_t& rem) noexcept
{
    if (d == 0) {
        quot = 0xFFFFFFFFu;
        rem = n;
    } else {
        quot = n / d;
        rem = n % d;
    }
}

bool kernelMode(const ee::EEState& s) noexcept
{
    const std::uint32_t st = s.cop0[ee::Cop0Reg::Status];
    return (st & (ee::status::EXL | ee::status::ERL)) != 0 || (st & ee::status::KSU_MASK) == 0;
}

bool usesCop2(Op op) noexcept
{
    switch (op) {
    case Op::Lqc2: case Op::Sqc2: case Op::Qmfc2: case Op::Qmtc2: case Op::Cfc2: case Op::Ctc2:
    case Op::Bc2f: case Op::Bc2t: case Op::Bc2fl: case Op::Bc2tl:
        return true;
    default:
        return mips::info(op).flags & mips::kVu0Macro;
    }
}

class Executor {
public:
    Executor(ee::EEState& s, Bus bus, Environment& env, const mips::Instruction& i) noexcept
        : s_(s), bus_(bus), env_(env), i_(i)
    {
    }

    Outcome run();

private:
    // Register access. Writes to $zero are performed and undone by enforceHardwired() afterwards.
    GuestGpr& gpr(unsigned r) noexcept { return s_.gpr[r & 31u]; }
    std::uint64_t rs() const noexcept { return s_.gpr[i_.rs].ud[0]; }
    std::uint64_t rt() const noexcept { return s_.gpr[i_.rt].ud[0]; }
    std::uint32_t rs32() const noexcept { return static_cast<std::uint32_t>(rs()); }
    std::uint32_t rt32() const noexcept { return static_cast<std::uint32_t>(rt()); }
    void setRd(std::uint64_t v) noexcept { s_.gpr[i_.rd].ud[0] = v; }
    void setRt(std::uint64_t v) noexcept { s_.gpr[i_.rt].ud[0] = v; }
    std::uint32_t address() const noexcept { return rs32() + static_cast<std::uint32_t>(i_.simm); }
    std::uint32_t branchTarget() const noexcept { return i_.address + 4u + (static_cast<std::uint32_t>(i_.simm) << 2); }

    Outcome branchIf(bool cond) const noexcept { return Outcome::branch(cond, i_.has(mips::kLikely), branchTarget()); }

    Outcome integer();
    Outcome memory();
    Outcome hiLo();
    Outcome mmi();
    Outcome cop0();
    Outcome fpu();

    void fpuArith(std::uint32_t& dst, const ps2f::Result& r) noexcept;

    ee::EEState& s_;
    Bus bus_;
    Environment& env_;
    const mips::Instruction& i_;
};

Outcome Executor::run()
{
    const std::uint32_t flags = i_.flags();
    if (i_.op == Op::Invalid) {
        return Outcome::fault(ExcCode::RI, 0, "reserved instruction");
    }
    if ((flags & mips::kCop0) != 0 && !kernelMode(s_) && (s_.cop0[ee::Cop0Reg::Status] & ee::status::CU0) == 0) {
        return Outcome::copUnusable(0);
    }
    if ((flags & mips::kFpu) != 0 && (s_.cop0[ee::Cop0Reg::Status] & ee::status::CU1) == 0) {
        return Outcome::copUnusable(1);
    }
    if (usesCop2(i_.op) && (s_.cop0[ee::Cop0Reg::Status] & ee::status::CU2) == 0) {
        return Outcome::copUnusable(2);
    }
    if ((flags & mips::kVu0Macro) != 0 || usesCop2(i_.op)) {
        return detail::executeCop2(s_, bus_, env_, i_);
    }
    if ((flags & (mips::kLoad | mips::kStore)) != 0) {
        return memory(); // includes lwc1/swc1
    }
    if ((flags & mips::kFpu) != 0) {
        return fpu();
    }
    if ((flags & mips::kCop0) != 0) {
        return cop0();
    }
    if ((flags & mips::kMmi) != 0) {
        return mmi();
    }
    return integer();
}

// --- Integer, control flow, traps -------------------------------------------------------------

Outcome Executor::integer()
{
    const std::uint64_t a = rs();
    const std::uint64_t b = rt();
    const auto sa = static_cast<std::uint32_t>(i_.sa);
    const auto sa64 = static_cast<std::int64_t>(a);
    const auto sb64 = static_cast<std::int64_t>(b);
    const auto imm = static_cast<std::uint64_t>(static_cast<std::int64_t>(i_.simm));

    switch (i_.op) {
    // Shifts (32-bit results are sign-extended into the low doubleword).
    case Op::Sll: setRd(sext32(rt32() << sa)); break;
    case Op::Srl: setRd(sext32(rt32() >> sa)); break;
    case Op::Sra: setRd(sext32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rt32()) >> sa))); break;
    case Op::Sllv: setRd(sext32(rt32() << (rs32() & 31u))); break;
    case Op::Srlv: setRd(sext32(rt32() >> (rs32() & 31u))); break;
    case Op::Srav: setRd(sext32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rt32()) >> (rs32() & 31u)))); break;
    case Op::Dsll: setRd(b << sa); break;
    case Op::Dsrl: setRd(b >> sa); break;
    case Op::Dsra: setRd(static_cast<std::uint64_t>(sb64 >> sa)); break;
    case Op::Dsll32: setRd(b << (sa + 32u)); break;
    case Op::Dsrl32: setRd(b >> (sa + 32u)); break;
    case Op::Dsra32: setRd(static_cast<std::uint64_t>(sb64 >> (sa + 32u))); break;
    case Op::Dsllv: setRd(b << (a & 63u)); break;
    case Op::Dsrlv: setRd(b >> (a & 63u)); break;
    case Op::Dsrav: setRd(static_cast<std::uint64_t>(sb64 >> (a & 63u))); break;

    // Arithmetic. add/addi/sub/dadd/daddi/dsub trap on signed overflow and then write nothing.
    case Op::Add: case Op::Addi: case Op::Sub: {
        const auto x = static_cast<std::int64_t>(static_cast<std::int32_t>(rs32()));
        const std::int64_t y = i_.op == Op::Addi ? static_cast<std::int64_t>(i_.simm)
                               : static_cast<std::int64_t>(static_cast<std::int32_t>(rt32()));
        const std::int64_t r = i_.op == Op::Sub ? x - y : x + y;
        if (r < std::numeric_limits<std::int32_t>::min() || r > std::numeric_limits<std::int32_t>::max()) {
            return Outcome::fault(ExcCode::Ov, 0, "integer overflow");
        }
        const std::uint64_t v = sext32(static_cast<std::uint32_t>(r));
        if (i_.op == Op::Addi) setRt(v); else setRd(v);
        break;
    }
    case Op::Addu: setRd(sext32(rs32() + rt32())); break;
    case Op::Addiu: setRt(sext32(rs32() + static_cast<std::uint32_t>(i_.simm))); break;
    case Op::Subu: setRd(sext32(rs32() - rt32())); break;
    case Op::Dadd: case Op::Daddi: case Op::Dsub: {
        const std::int64_t y = i_.op == Op::Daddi ? static_cast<std::int64_t>(i_.simm) : sb64;
        const bool subtract = i_.op == Op::Dsub;
        const std::uint64_t ur = subtract ? a - static_cast<std::uint64_t>(y) : a + static_cast<std::uint64_t>(y);
        const auto r = static_cast<std::int64_t>(ur);
        const bool overflow = subtract ? ((sa64 ^ y) & (sa64 ^ r)) < 0 : ((sa64 ^ r) & (y ^ r)) < 0;
        if (overflow) {
            return Outcome::fault(ExcCode::Ov, 0, "integer overflow");
        }
        if (i_.op == Op::Daddi) setRt(static_cast<std::uint64_t>(r)); else setRd(static_cast<std::uint64_t>(r));
        break;
    }
    case Op::Daddu: setRd(a + b); break;
    case Op::Daddiu: setRt(a + imm); break;
    case Op::Dsubu: setRd(a - b); break;

    // Logic and compare (64-bit on the low doubleword).
    case Op::And: setRd(a & b); break;
    case Op::Or: setRd(a | b); break;
    case Op::Xor: setRd(a ^ b); break;
    case Op::Nor: setRd(~(a | b)); break;
    case Op::Andi: setRt(a & i_.uimm); break;
    case Op::Ori: setRt(a | i_.uimm); break;
    case Op::Xori: setRt(a ^ i_.uimm); break;
    case Op::Lui: setRt(sext32(i_.uimm << 16)); break;
    case Op::Slt: setRd(sa64 < sb64 ? 1u : 0u); break;
    case Op::Sltu: setRd(a < b ? 1u : 0u); break;
    case Op::Slti: setRt(sa64 < static_cast<std::int64_t>(i_.simm) ? 1u : 0u); break;
    case Op::Sltiu: setRt(a < imm ? 1u : 0u); break;
    case Op::Movz: if (b == 0) setRd(a); break;
    case Op::Movn: if (b != 0) setRd(a); break;

    // Shift-amount register (holds a byte count, as in PCSX2; docs/interpreter.md "SA").
    case Op::Mfsa: setRd(s_.sa); break;
    case Op::Mtsa: s_.sa = rs32(); break;
    case Op::Mtsab: s_.sa = (rs32() & 0xFu) ^ (i_.uimm & 0xFu); break;
    case Op::Mtsah: s_.sa = ((rs32() & 0x7u) ^ (i_.uimm & 0x7u)) << 1; break;

    // HI/LO
    case Op::Mfhi: case Op::Mflo: case Op::Mthi: case Op::Mtlo: case Op::Mult: case Op::Multu:
    case Op::Div: case Op::Divu:
        return hiLo();

    // Branches and jumps. Link registers are written before the delay slot executes.
    case Op::Beq: case Op::Beql: return branchIf(a == b);
    case Op::Bne: case Op::Bnel: return branchIf(a != b);
    case Op::Blez: case Op::Blezl: return branchIf(sa64 <= 0);
    case Op::Bgtz: case Op::Bgtzl: return branchIf(sa64 > 0);
    case Op::Bltz: case Op::Bltzl: return branchIf(sa64 < 0);
    case Op::Bgez: case Op::Bgezl: return branchIf(sa64 >= 0);
    case Op::Bltzal: case Op::Bltzall: gpr(31).ud[0] = i_.address + 8u; return branchIf(sa64 < 0);
    case Op::Bgezal: case Op::Bgezall: gpr(31).ud[0] = i_.address + 8u; return branchIf(sa64 >= 0);
    case Op::J: return Outcome::branch(true, false, *mips::directTarget(i_));
    case Op::Jal: gpr(31).ud[0] = i_.address + 8u; return Outcome::branch(true, false, *mips::directTarget(i_));
    case Op::Jr: return Outcome::branch(true, false, rs32());
    case Op::Jalr: { const std::uint32_t target = rs32(); setRd(i_.address + 8u); return Outcome::branch(true, false, target); }

    // Traps and exceptions.
    case Op::Syscall: return Outcome::fault(ExcCode::Sys, 0, "syscall");
    case Op::Break: return Outcome::fault(ExcCode::Bp, 0, "break");
    case Op::Tge: case Op::Tgeu: case Op::Tlt: case Op::Tltu: case Op::Teq: case Op::Tne:
    case Op::Tgei: case Op::Tgeiu: case Op::Tlti: case Op::Tltiu: case Op::Teqi: case Op::Tnei: {
        const bool immediate = i_.op >= Op::Tgei && i_.op <= Op::Tnei;
        const std::uint64_t ub = immediate ? imm : b;
        const auto sb = static_cast<std::int64_t>(ub);
        bool trap = false;
        switch (i_.op) {
        case Op::Tge: case Op::Tgei: trap = sa64 >= sb; break;
        case Op::Tgeu: case Op::Tgeiu: trap = a >= ub; break;
        case Op::Tlt: case Op::Tlti: trap = sa64 < sb; break;
        case Op::Tltu: case Op::Tltiu: trap = a < ub; break;
        case Op::Teq: case Op::Teqi: trap = a == ub; break;
        default: trap = a != ub; break;
        }
        if (trap) return Outcome::fault(ExcCode::Tr, 0, "trap");
        break;
    }

    // No architectural effect in this model (no caches, a single in-order core).
    case Op::Sync: case Op::Pref: break;

    default:
        return Outcome::unimplemented("integer op not handled");
    }
    return {};
}

// --- HI/LO --------------------------------------------------------------------------------------

Outcome Executor::hiLo()
{
    // `pipe` selects HI/LO (lane 0) or HI1/LO1 (lane 1).
    const auto writeHiLo = [this](unsigned pipe, std::uint32_t lo, std::uint32_t hi) {
        s_.lo.ud[pipe] = sext32(lo);
        s_.hi.ud[pipe] = sext32(hi);
    };
    switch (i_.op) {
    case Op::Mfhi: setRd(s_.hi.ud[0]); break;
    case Op::Mflo: setRd(s_.lo.ud[0]); break;
    case Op::Mthi: s_.hi.ud[0] = rs(); break;
    case Op::Mtlo: s_.lo.ud[0] = rs(); break;
    case Op::Mfhi1: setRd(s_.hi.ud[1]); break;
    case Op::Mflo1: setRd(s_.lo.ud[1]); break;
    case Op::Mthi1: s_.hi.ud[1] = rs(); break;
    case Op::Mtlo1: s_.lo.ud[1] = rs(); break;
    case Op::Mult: case Op::Mult1: case Op::Multu: case Op::Multu1:
    case Op::Madd: case Op::Madd1: case Op::Maddu: case Op::Maddu1: {
        const unsigned pipe = (i_.op == Op::Mult1 || i_.op == Op::Multu1 || i_.op == Op::Madd1 || i_.op == Op::Maddu1) ? 1u : 0u;
        const bool isUnsigned = i_.op == Op::Multu || i_.op == Op::Multu1 || i_.op == Op::Maddu || i_.op == Op::Maddu1;
        const bool accumulate = i_.op == Op::Madd || i_.op == Op::Madd1 || i_.op == Op::Maddu || i_.op == Op::Maddu1;
        std::uint64_t product = isUnsigned
            ? std::uint64_t{rs32()} * std::uint64_t{rt32()}
            : static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(rs32())) *
                                         static_cast<std::int64_t>(static_cast<std::int32_t>(rt32())));
        if (accumulate) {
            product += (std::uint64_t{static_cast<std::uint32_t>(s_.hi.ud[pipe])} << 32) |
                       static_cast<std::uint32_t>(s_.lo.ud[pipe]);
        }
        writeHiLo(pipe, static_cast<std::uint32_t>(product), static_cast<std::uint32_t>(product >> 32));
        setRd(s_.lo.ud[pipe]);
        break;
    }
    case Op::Div: case Op::Div1: case Op::Divu: case Op::Divu1: {
        const unsigned pipe = (i_.op == Op::Div1 || i_.op == Op::Divu1) ? 1u : 0u;
        std::uint32_t q = 0;
        std::uint32_t r = 0;
        if (i_.op == Op::Div || i_.op == Op::Div1) {
            divide32(static_cast<std::int32_t>(rs32()), static_cast<std::int32_t>(rt32()), q, r);
        } else {
            divideU32(rs32(), rt32(), q, r);
        }
        writeHiLo(pipe, q, r);
        break;
    }
    default:
        return Outcome::unimplemented("hi/lo op not handled");
    }
    return {};
}

// --- Loads and stores ---------------------------------------------------------------------------

Outcome Executor::memory()
{
    const std::uint32_t addr = address();
    std::uint64_t v = 0;
    Outcome o;
    switch (i_.op) {
    case Op::Lb: if ((o = bus_.read(addr, 1, v)).stop == StopReason::None) setRt(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int8_t>(v)))); return o;
    case Op::Lbu: if ((o = bus_.read(addr, 1, v)).stop == StopReason::None) setRt(v); return o;
    case Op::Lh: if ((o = bus_.read(addr, 2, v)).stop == StopReason::None) setRt(static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(v)))); return o;
    case Op::Lhu: if ((o = bus_.read(addr, 2, v)).stop == StopReason::None) setRt(v); return o;
    case Op::Lw: if ((o = bus_.read(addr, 4, v)).stop == StopReason::None) setRt(sext32(v)); return o;
    case Op::Lwu: if ((o = bus_.read(addr, 4, v)).stop == StopReason::None) setRt(v); return o;
    case Op::Ld: if ((o = bus_.read(addr, 8, v)).stop == StopReason::None) setRt(v); return o;
    case Op::Lwc1: if ((o = bus_.read(addr, 4, v)).stop == StopReason::None) s_.fpu.fpr[i_.rt] = static_cast<std::uint32_t>(v); return o;
    case Op::Sb: return bus_.write(addr, 1, rt());
    case Op::Sh: return bus_.write(addr, 2, rt());
    case Op::Sw: return bus_.write(addr, 4, rt());
    case Op::Sd: return bus_.write(addr, 8, rt());
    case Op::Swc1: return bus_.write(addr, 4, s_.fpu.fpr[i_.rt]);
    case Op::Lq: {
        runtime::U128 q;
        o = bus_.read128(addr & ~15u, q); // the low four address bits are ignored
        if (o.stop == StopReason::None) {
            gpr(i_.rt).ud[0] = q.lo;
            gpr(i_.rt).ud[1] = q.hi;
        }
        return o;
    }
    case Op::Sq: {
        const GuestGpr& g = s_.gpr[i_.rt];
        return bus_.write128(addr & ~15u, runtime::U128{g.ud[0], g.ud[1]});
    }

    // Unaligned partial accesses (little-endian): aligned read, merge, aligned write.
    case Op::Lwl: case Op::Lwr: {
        const unsigned shift = (addr & 3u) * 8u;
        if ((o = bus_.read(addr & ~3u, 4, v)).stop != StopReason::None) return o;
        const auto mem = static_cast<std::uint32_t>(v);
        const std::uint32_t old = rt32();
        if (i_.op == Op::Lwl) {
            setRt(sext32((old & (0x00FFFFFFu >> shift)) | (mem << (24u - shift))));
        } else if (shift == 0) {
            setRt(sext32(mem)); // the whole word: sign-extended
        } else {
            // Partial LWR leaves bits 63..32 unchanged (docs/interpreter.md "Unaligned").
            const std::uint32_t merged = (old & (0xFFFFFF00u << (24u - shift))) | (mem >> shift);
            setRt((rt() & 0xFFFFFFFF00000000ull) | merged);
        }
        return o;
    }
    case Op::Ldl: case Op::Ldr: {
        const unsigned shift = (addr & 7u) * 8u;
        if ((o = bus_.read(addr & ~7u, 8, v)).stop != StopReason::None) return o;
        const std::uint64_t old = rt();
        if (i_.op == Op::Ldl) {
            setRt((old & (0x00FFFFFFFFFFFFFFull >> shift)) | (v << (56u - shift)));
        } else {
            const std::uint64_t keep = shift == 0 ? 0 : (0xFFFFFFFFFFFFFF00ull << (56u - shift));
            setRt((old & keep) | (v >> shift));
        }
        return o;
    }
    case Op::Swl: case Op::Swr: {
        const unsigned shift = (addr & 3u) * 8u;
        if ((o = bus_.read(addr & ~3u, 4, v)).stop != StopReason::None) {
            o.exception = ExcCode::TLBS == o.exception || ExcCode::TLBL == o.exception ? ExcCode::TLBS : ExcCode::AdES;
            return o;
        }
        const auto mem = static_cast<std::uint32_t>(v);
        const std::uint32_t reg = rt32();
        std::uint32_t merged = 0;
        if (i_.op == Op::Swl) {
            const std::uint32_t keep = shift == 24 ? 0u : (0xFFFFFF00u << shift);
            merged = (mem & keep) | (reg >> (24u - shift));
        } else {
            const std::uint32_t keep = shift == 0 ? 0u : (0x00FFFFFFu >> (24u - shift));
            merged = (mem & keep) | (reg << shift);
        }
        return bus_.write(addr & ~3u, 4, merged);
    }
    case Op::Sdl: case Op::Sdr: {
        const unsigned shift = (addr & 7u) * 8u;
        if ((o = bus_.read(addr & ~7u, 8, v)).stop != StopReason::None) {
            o.exception = ExcCode::TLBS == o.exception || ExcCode::TLBL == o.exception ? ExcCode::TLBS : ExcCode::AdES;
            return o;
        }
        const std::uint64_t reg = rt();
        std::uint64_t merged = 0;
        if (i_.op == Op::Sdl) {
            const std::uint64_t keep = shift == 56 ? 0 : (0xFFFFFFFFFFFFFF00ull << shift);
            merged = (v & keep) | (reg >> (56u - shift));
        } else {
            const std::uint64_t keep = shift == 0 ? 0 : (0x00FFFFFFFFFFFFFFull >> (56u - shift));
            merged = (v & keep) | (reg << shift);
        }
        return bus_.write(addr & ~7u, 8, merged);
    }
    default:
        return Outcome::unimplemented("memory op not handled");
    }
}

// --- MMI ----------------------------------------------------------------------------------------

Outcome Executor::mmi()
{
    using u8 = std::uint8_t;
    using s8 = std::int8_t;
    using u16 = std::uint16_t;
    using s16 = std::int16_t;
    using u32 = std::uint32_t;
    using s32 = std::int32_t;
    using u64 = std::uint64_t;

    const GuestGpr a = s_.gpr[i_.rs];
    const GuestGpr b = s_.gpr[i_.rt];
    const unsigned sa = i_.sa;
    GuestGpr& d = gpr(i_.rd);

    switch (i_.op) {
    // Non-parallel MMI-class instructions.
    case Op::Madd: case Op::Maddu: case Op::Madd1: case Op::Maddu1:
    case Op::Mult1: case Op::Multu1: case Op::Div1: case Op::Divu1:
    case Op::Mfhi1: case Op::Mthi1: case Op::Mflo1: case Op::Mtlo1:
        return hiLo();
    case Op::Plzcw: {
        // Leading bits equal to the sign bit, not counting the sign bit itself, per word.
        for (unsigned w = 0; w < 2; ++w) {
            const u32 x = a.u32(w);
            const u32 y = (x & 0x80000000u) != 0 ? ~x : x;
            d.setU32(w, static_cast<u32>(std::countl_zero(y)) - 1u);
        }
        break;
    }

    // Parallel shifts by an immediate.
    case Op::Psllh: d = lanewise1<u16>(b, [sa](u16 x) { return x << (sa & 15u); }); break;
    case Op::Psrlh: d = lanewise1<u16>(b, [sa](u16 x) { return x >> (sa & 15u); }); break;
    case Op::Psrah: d = lanewise1<s16>(b, [sa](s16 x) { return x >> (sa & 15u); }); break;
    case Op::Psllw: d = lanewise1<u32>(b, [sa](u32 x) { return x << sa; }); break;
    case Op::Psrlw: d = lanewise1<u32>(b, [sa](u32 x) { return x >> sa; }); break;
    case Op::Psraw: d = lanewise1<s32>(b, [sa](s32 x) { return x >> sa; }); break;

    // Wrapping and saturating add/subtract.
    case Op::Paddw: d = lanewise<u32>(a, b, [](u32 x, u32 y) { return x + y; }); break;
    case Op::Psubw: d = lanewise<u32>(a, b, [](u32 x, u32 y) { return x - y; }); break;
    case Op::Paddh: d = lanewise<u16>(a, b, [](u16 x, u16 y) { return x + y; }); break;
    case Op::Psubh: d = lanewise<u16>(a, b, [](u16 x, u16 y) { return x - y; }); break;
    case Op::Paddb: d = lanewise<u8>(a, b, [](u8 x, u8 y) { return x + y; }); break;
    case Op::Psubb: d = lanewise<u8>(a, b, [](u8 x, u8 y) { return x - y; }); break;
    case Op::Paddsw: d = lanewise<s32>(a, b, [](s32 x, s32 y) { return saturate<s32>(std::int64_t{x} + y); }); break;
    case Op::Psubsw: d = lanewise<s32>(a, b, [](s32 x, s32 y) { return saturate<s32>(std::int64_t{x} - y); }); break;
    case Op::Paddsh: d = lanewise<s16>(a, b, [](s16 x, s16 y) { return saturate<s16>(s32{x} + y); }); break;
    case Op::Psubsh: d = lanewise<s16>(a, b, [](s16 x, s16 y) { return saturate<s16>(s32{x} - y); }); break;
    case Op::Paddsb: d = lanewise<s8>(a, b, [](s8 x, s8 y) { return saturate<s8>(s32{x} + y); }); break;
    case Op::Psubsb: d = lanewise<s8>(a, b, [](s8 x, s8 y) { return saturate<s8>(s32{x} - y); }); break;
    case Op::Padduw: d = lanewise<u32>(a, b, [](u32 x, u32 y) { return saturate<u32>(std::int64_t{x} + y); }); break;
    case Op::Psubuw: d = lanewise<u32>(a, b, [](u32 x, u32 y) { return saturate<u32>(std::int64_t{x} - std::int64_t{y}); }); break;
    case Op::Padduh: d = lanewise<u16>(a, b, [](u16 x, u16 y) { return saturate<u16>(s32{x} + y); }); break;
    case Op::Psubuh: d = lanewise<u16>(a, b, [](u16 x, u16 y) { return saturate<u16>(s32{x} - s32{y}); }); break;
    case Op::Paddub: d = lanewise<u8>(a, b, [](u8 x, u8 y) { return saturate<u8>(s32{x} + y); }); break;
    case Op::Psubub: d = lanewise<u8>(a, b, [](u8 x, u8 y) { return saturate<u8>(s32{x} - s32{y}); }); break;
    case Op::Padsbh: {
        Lanes<u16> x = lanes<u16>(a);
        const Lanes<u16> y = lanes<u16>(b);
        for (unsigned n = 0; n < 8; ++n) x[n] = static_cast<u16>(n < 4 ? x[n] - y[n] : x[n] + y[n]);
        d = pack<u16>(x);
        break;
    }

    // Compare, min, max, abs.
    case Op::Pcgtw: d = lanewise<s32>(a, b, [](s32 x, s32 y) { return x > y ? -1 : 0; }); break;
    case Op::Pcgth: d = lanewise<s16>(a, b, [](s16 x, s16 y) { return x > y ? -1 : 0; }); break;
    case Op::Pcgtb: d = lanewise<s8>(a, b, [](s8 x, s8 y) { return x > y ? -1 : 0; }); break;
    case Op::Pceqw: d = lanewise<u32>(a, b, [](u32 x, u32 y) { return x == y ? 0xFFFFFFFFu : 0u; }); break;
    case Op::Pceqh: d = lanewise<u16>(a, b, [](u16 x, u16 y) { return x == y ? 0xFFFFu : 0u; }); break;
    case Op::Pceqb: d = lanewise<u8>(a, b, [](u8 x, u8 y) { return x == y ? 0xFFu : 0u; }); break;
    case Op::Pmaxw: d = lanewise<s32>(a, b, [](s32 x, s32 y) { return x > y ? x : y; }); break;
    case Op::Pmaxh: d = lanewise<s16>(a, b, [](s16 x, s16 y) { return x > y ? x : y; }); break;
    case Op::Pminw: d = lanewise<s32>(a, b, [](s32 x, s32 y) { return x < y ? x : y; }); break;
    case Op::Pminh: d = lanewise<s16>(a, b, [](s16 x, s16 y) { return x < y ? x : y; }); break;
    case Op::Pabsw: d = lanewise1<s32>(b, [](s32 x) { return x == std::numeric_limits<s32>::min() ? std::numeric_limits<s32>::max() : (x < 0 ? -x : x); }); break;
    case Op::Pabsh: d = lanewise1<s16>(b, [](s16 x) { return x == std::numeric_limits<s16>::min() ? std::numeric_limits<s16>::max() : (x < 0 ? -x : x); }); break;

    // Logic.
    case Op::Pand: d.ud[0] = a.ud[0] & b.ud[0]; d.ud[1] = a.ud[1] & b.ud[1]; break;
    case Op::Por: d.ud[0] = a.ud[0] | b.ud[0]; d.ud[1] = a.ud[1] | b.ud[1]; break;
    case Op::Pxor: d.ud[0] = a.ud[0] ^ b.ud[0]; d.ud[1] = a.ud[1] ^ b.ud[1]; break;
    case Op::Pnor: d.ud[0] = ~(a.ud[0] | b.ud[0]); d.ud[1] = ~(a.ud[1] | b.ud[1]); break;

    // Interleave, pack, copy, rearrange.
    case Op::Pextlw: case Op::Pextuw: {
        const unsigned base = i_.op == Op::Pextlw ? 0u : 2u;
        const Lanes<u32> x = lanes<u32>(a), y = lanes<u32>(b);
        d = pack<u32>({y[base], x[base], y[base + 1], x[base + 1]});
        break;
    }
    case Op::Pextlh: case Op::Pextuh: {
        const unsigned base = i_.op == Op::Pextlh ? 0u : 4u;
        const Lanes<u16> x = lanes<u16>(a), y = lanes<u16>(b);
        Lanes<u16> r{};
        for (unsigned n = 0; n < 4; ++n) { r[2 * n] = y[base + n]; r[2 * n + 1] = x[base + n]; }
        d = pack<u16>(r);
        break;
    }
    case Op::Pextlb: case Op::Pextub: {
        const unsigned base = i_.op == Op::Pextlb ? 0u : 8u;
        const Lanes<u8> x = lanes<u8>(a), y = lanes<u8>(b);
        Lanes<u8> r{};
        for (unsigned n = 0; n < 8; ++n) { r[2 * n] = y[base + n]; r[2 * n + 1] = x[base + n]; }
        d = pack<u8>(r);
        break;
    }
    case Op::Ppacw: { const Lanes<u32> x = lanes<u32>(a), y = lanes<u32>(b); d = pack<u32>({y[0], y[2], x[0], x[2]}); break; }
    case Op::Ppach: {
        const Lanes<u16> x = lanes<u16>(a), y = lanes<u16>(b);
        Lanes<u16> r{};
        for (unsigned n = 0; n < 4; ++n) { r[n] = y[2 * n]; r[n + 4] = x[2 * n]; }
        d = pack<u16>(r);
        break;
    }
    case Op::Ppacb: {
        const Lanes<u8> x = lanes<u8>(a), y = lanes<u8>(b);
        Lanes<u8> r{};
        for (unsigned n = 0; n < 8; ++n) { r[n] = y[2 * n]; r[n + 8] = x[2 * n]; }
        d = pack<u8>(r);
        break;
    }
    case Op::Pinth: {
        const Lanes<u16> x = lanes<u16>(a), y = lanes<u16>(b);
        Lanes<u16> r{};
        for (unsigned n = 0; n < 4; ++n) { r[2 * n] = y[n]; r[2 * n + 1] = x[n + 4]; }
        d = pack<u16>(r);
        break;
    }
    case Op::Pinteh: {
        const Lanes<u16> x = lanes<u16>(a), y = lanes<u16>(b);
        Lanes<u16> r{};
        for (unsigned n = 0; n < 4; ++n) { r[2 * n] = y[2 * n]; r[2 * n + 1] = x[2 * n]; }
        d = pack<u16>(r);
        break;
    }
    case Op::Pcpyld: { const u64 lo = b.ud[0], hi = a.ud[0]; d.ud[0] = lo; d.ud[1] = hi; break; }
    case Op::Pcpyud: { const u64 lo = a.ud[1], hi = b.ud[1]; d.ud[0] = lo; d.ud[1] = hi; break; }
    case Op::Pcpyh: { const Lanes<u16> y = lanes<u16>(b); d = pack<u16>({y[0], y[0], y[0], y[0], y[4], y[4], y[4], y[4]}); break; }
    case Op::Pexeh: { const Lanes<u16> y = lanes<u16>(b); d = pack<u16>({y[2], y[1], y[0], y[3], y[6], y[5], y[4], y[7]}); break; }
    case Op::Prevh: { const Lanes<u16> y = lanes<u16>(b); d = pack<u16>({y[3], y[2], y[1], y[0], y[7], y[6], y[5], y[4]}); break; }
    case Op::Pexch: { const Lanes<u16> y = lanes<u16>(b); d = pack<u16>({y[0], y[2], y[1], y[3], y[4], y[6], y[5], y[7]}); break; }
    case Op::Pexew: { const Lanes<u32> y = lanes<u32>(b); d = pack<u32>({y[2], y[1], y[0], y[3]}); break; }
    case Op::Pexcw: { const Lanes<u32> y = lanes<u32>(b); d = pack<u32>({y[0], y[2], y[1], y[3]}); break; }
    case Op::Prot3w: { const Lanes<u32> y = lanes<u32>(b); d = pack<u32>({y[1], y[2], y[0], y[3]}); break; }
    case Op::Pext5: d = lanewise1<u32>(b, [](u32 x) {
        return ((x & 0x1Fu) << 3) | ((x & 0x3E0u) << 6) | ((x & 0x7C00u) << 9) | ((x & 0x8000u) << 16); }); break;
    case Op::Ppac5: d = lanewise1<u32>(b, [](u32 x) {
        return ((x >> 3) & 0x1Fu) | ((x >> 6) & 0x3E0u) | ((x >> 9) & 0x7C00u) | ((x >> 16) & 0x8000u); }); break;
    case Op::Qfsrv: {
        // (rs:rt) >> (SA * 8), low 128 bits. SA holds a byte count (see Mtsab).
        const unsigned bits = (s_.sa & 0xFu) * 8u;
        GuestGpr r = b;
        if (bits >= 64) {
            const unsigned n = bits - 64;
            r.ud[0] = n == 0 ? b.ud[1] : (b.ud[1] >> n) | (a.ud[0] << (64 - n));
            r.ud[1] = n == 0 ? a.ud[0] : (a.ud[0] >> n) | (a.ud[1] << (64 - n));
        } else if (bits != 0) {
            r.ud[0] = (b.ud[0] >> bits) | (b.ud[1] << (64 - bits));
            r.ud[1] = (b.ud[1] >> bits) | (a.ud[0] << (64 - bits));
        }
        d = r;
        break;
    }

    // Variable word shifts on words 0 and 2, sign-extended to 64 bits.
    case Op::Psllvw: case Op::Psrlvw: case Op::Psravw: {
        for (unsigned w = 0; w < 2; ++w) {
            const u32 x = b.u32(w * 2);
            const u32 n = a.u32(w * 2) & 31u;
            const u32 r = i_.op == Op::Psllvw ? x << n
                        : i_.op == Op::Psrlvw ? x >> n
                                              : static_cast<u32>(static_cast<s32>(x) >> n);
            d.ud[w] = sext32(r);
        }
        break;
    }

    // HI/LO parallel moves.
    case Op::Pmfhi: d = s_.hi; break;
    case Op::Pmflo: d = s_.lo; break;
    case Op::Pmthi: s_.hi = a; break;
    case Op::Pmtlo: s_.lo = a; break;
    case Op::Pmfhl: {
        const GuestGpr lo = s_.lo, hi = s_.hi;
        switch (sa) {
        case 0: d = pack<u32>({lo.u32(0), hi.u32(0), lo.u32(2), hi.u32(2)}); break; // .lw
        case 1: d = pack<u32>({lo.u32(1), hi.u32(1), lo.u32(3), hi.u32(3)}); break; // .uw
        case 2: // .slw: (HI.w:LO.w) saturated to 32 bits, sign-extended
            for (unsigned w = 0; w < 2; ++w) {
                const auto v = static_cast<std::int64_t>((std::uint64_t{hi.u32(w * 2)} << 32) | lo.u32(w * 2));
                d.ud[w] = static_cast<std::uint64_t>(static_cast<std::int64_t>(saturate<s32>(v)));
            }
            break;
        case 3: d = pack<u16>({lo.u16(0), lo.u16(2), hi.u16(0), hi.u16(2), lo.u16(4), lo.u16(6), hi.u16(4), hi.u16(6)}); break; // .lh
        default: // .sh: each 32-bit word saturated to 16 bits
            d = pack<u16>({static_cast<u16>(saturate<s16>(lo.s32(0))), static_cast<u16>(saturate<s16>(lo.s32(1))),
                           static_cast<u16>(saturate<s16>(hi.s32(0))), static_cast<u16>(saturate<s16>(hi.s32(1))),
                           static_cast<u16>(saturate<s16>(lo.s32(2))), static_cast<u16>(saturate<s16>(lo.s32(3))),
                           static_cast<u16>(saturate<s16>(hi.s32(2))), static_cast<u16>(saturate<s16>(hi.s32(3)))});
            break;
        }
        break;
    }
    case Op::Pmthl: // .lw
        s_.lo.setU32(0, a.u32(0));
        s_.hi.setU32(0, a.u32(1));
        s_.lo.setU32(2, a.u32(2));
        s_.hi.setU32(2, a.u32(3));
        break;

    // Parallel word multiply / multiply-add on words 0 and 2 (results to HI/LO lanes 0 and 1).
    case Op::Pmultw: case Op::Pmultuw: case Op::Pmaddw: case Op::Pmadduw: case Op::Pmsubw: {
        const bool isUnsigned = i_.op == Op::Pmultuw || i_.op == Op::Pmadduw;
        for (unsigned lane = 0; lane < 2; ++lane) {
            const unsigned w = lane * 2;
            std::uint64_t product = isUnsigned
                ? std::uint64_t{a.u32(w)} * b.u32(w)
                : static_cast<std::uint64_t>(std::int64_t{a.s32(w)} * std::int64_t{b.s32(w)});
            const std::uint64_t acc = (std::uint64_t{s_.hi.u32(w)} << 32) | s_.lo.u32(w);
            if (i_.op == Op::Pmaddw || i_.op == Op::Pmadduw) product = acc + product;
            if (i_.op == Op::Pmsubw) product = acc - product;
            s_.lo.ud[lane] = sext32(static_cast<u32>(product));
            s_.hi.ud[lane] = sext32(static_cast<u32>(product >> 32));
            d.ud[lane] = product;
        }
        break;
    }
    case Op::Pdivw: case Op::Pdivuw: {
        for (unsigned lane = 0; lane < 2; ++lane) {
            u32 q = 0, r = 0;
            if (i_.op == Op::Pdivw) divide32(a.s32(lane * 2), b.s32(lane * 2), q, r);
            else divideU32(a.u32(lane * 2), b.u32(lane * 2), q, r);
            s_.lo.ud[lane] = sext32(q);
            s_.hi.ud[lane] = sext32(r);
        }
        break;
    }
    case Op::Pdivbw: {
        // Four words divided by the signed halfword 0 of rt.
        const auto divisor = static_cast<s32>(static_cast<s16>(b.u16(0)));
        for (unsigned w = 0; w < 4; ++w) {
            u32 q = 0, r = 0;
            divide32(a.s32(w), divisor, q, r);
            s_.lo.setU32(w, q);
            s_.hi.setU32(w, r);
        }
        break;
    }

    // Parallel halfword multiply(-add/-sub): products i go to LO.w0, LO.w1, HI.w0, HI.w1, LO.w2,
    // LO.w3, HI.w2, HI.w3; rd receives LO.w0, HI.w0, LO.w2, HI.w2.
    case Op::Pmulth: case Op::Pmaddh: case Op::Pmsubh: {
        const Lanes<s16> x = lanes<s16>(a), y = lanes<s16>(b);
        for (unsigned n = 0; n < 8; ++n) {
            GuestGpr& target = ((n >> 1) & 1u) == 0 ? s_.lo : s_.hi;
            const unsigned word = (n & 1u) + ((n >> 2) * 2u);
            const auto product = static_cast<u32>(s32{x[n]} * s32{y[n]});
            const u32 old = target.u32(word);
            target.setU32(word, i_.op == Op::Pmulth ? product : (i_.op == Op::Pmaddh ? old + product : old - product));
        }
        d = pack<u32>({s_.lo.u32(0), s_.hi.u32(0), s_.lo.u32(2), s_.hi.u32(2)});
        break;
    }
    case Op::Phmadh: case Op::Phmsbh: {
        // Horizontal pairs. The odd words of HI/LO receive the second product (PHMADH) or its
        // complement (PHMSBH): undocumented behaviour measured by the PCSX2 project.
        const Lanes<s16> x = lanes<s16>(a), y = lanes<s16>(b);
        for (unsigned pair = 0; pair < 4; ++pair) {
            GuestGpr& target = (pair & 1u) == 0 ? s_.lo : s_.hi;
            const unsigned word = (pair >> 1) * 2u;
            const auto second = static_cast<u32>(s32{x[2 * pair + 1]} * s32{y[2 * pair + 1]});
            const auto first = static_cast<u32>(s32{x[2 * pair]} * s32{y[2 * pair]});
            if (i_.op == Op::Phmadh) {
                target.setU32(word, second + first);
                target.setU32(word + 1, second);
            } else {
                target.setU32(word, second - first);
                target.setU32(word + 1, ~second);
            }
        }
        d = pack<u32>({s_.lo.u32(0), s_.hi.u32(0), s_.lo.u32(2), s_.hi.u32(2)});
        break;
    }

    default:
        return Outcome::unimplemented("MMI op not handled");
    }
    return {};
}

// --- COP0 ---------------------------------------------------------------------------------------

Outcome Executor::cop0()
{
    using ee::Cop0Reg;
    ee::Cop0State& c = s_.cop0;
    switch (i_.op) {
    case Op::Mfc0: {
        std::uint32_t v = c.r[i_.rd];
        if (i_.rd == 24) {
            // Breakpoint registers, selected by the low bits of the instruction (EE Core manual:
            // mfbpc 0, mfiab 2, mfiabm 3, mfdab 4, mfdabm 5, mfdvb 6, mfdvbm 7).
            const std::uint32_t sel = i_.word & 7u;
            const std::uint32_t regs[8] = {c.bpc, c.bpc, c.iab, c.iabm, c.dab, c.dabm, c.dvb, c.dvbm};
            v = regs[sel];
        } else if (i_.rd == 25) {
            // Performance counters: bit 0 clear = PCCR (mfps), set = PCR0/PCR1 by bit 1 (mfpc).
            v = (i_.word & 1u) == 0 ? c.pccr : (((i_.word >> 1) & 1u) == 0 ? c.pcr0 : c.pcr1);
        }
        setRt(sext32(v));
        break;
    }
    case Op::Mtc0: {
        const std::uint32_t v = rt32();
        switch (i_.rd) {
        case static_cast<unsigned>(Cop0Reg::PRId):
        case static_cast<unsigned>(Cop0Reg::BadVAddr):
            break; // read-only
        case static_cast<unsigned>(Cop0Reg::Compare):
            c.r[i_.rd] = v;
            c[Cop0Reg::Cause] &= ~ee::cause::IP7; // writing Compare acknowledges the timer
            break;
        case 24: {
            const std::uint32_t sel = i_.word & 7u;
            std::uint32_t* regs[8] = {&c.bpc, &c.bpc, &c.iab, &c.iabm, &c.dab, &c.dabm, &c.dvb, &c.dvbm};
            *regs[sel] = v;
            break;
        }
        case 25:
            if ((i_.word & 1u) == 0) c.pccr = v;
            else if (((i_.word >> 1) & 1u) == 0) c.pcr0 = v;
            else c.pcr1 = v;
            break;
        default:
            c.r[i_.rd] = v;
            break;
        }
        break;
    }
    case Op::Bc0f: case Op::Bc0t: case Op::Bc0fl: case Op::Bc0tl: {
        if (!env_.cpcond0) return Outcome::unimplemented("bc0*: CPCOND0 (DMA status) not provided");
        const bool cond = env_.cpcond0();
        return branchIf((i_.op == Op::Bc0t || i_.op == Op::Bc0tl) ? cond : !cond);
    }
    case Op::Eret: {
        Outcome o;
        o.flow = Flow::Eret;
        std::uint32_t& st = c[Cop0Reg::Status];
        if ((st & ee::status::ERL) != 0) {
            o.target = c[Cop0Reg::ErrorEPC];
            st &= ~ee::status::ERL;
        } else {
            o.target = c[Cop0Reg::EPC];
            st &= ~ee::status::EXL;
        }
        return o;
    }
    case Op::Ei: case Op::Di: {
        std::uint32_t& st = c[Cop0Reg::Status];
        if ((st & ee::status::EDI) != 0 || kernelMode(s_)) {
            st = i_.op == Op::Ei ? (st | ee::status::EIE) : (st & ~ee::status::EIE);
        }
        break;
    }
    case Op::Tlbr: case Op::Tlbwi: case Op::Tlbwr: {
        // The TLB is kept as architectural state only; the fixed memory model does not consult it.
        const std::uint32_t index = (i_.op == Op::Tlbwr ? c[Cop0Reg::Random] : c[Cop0Reg::Index]) & 63u;
        if (index >= ee::kTlbEntries) break; // undefined on hardware; ignored
        ee::TlbEntry& e = c.tlb[index];
        if (i_.op == Op::Tlbr) {
            c[Cop0Reg::PageMask] = e.pageMask;
            c[Cop0Reg::EntryHi] = e.entryHi;
            c[Cop0Reg::EntryLo0] = e.entryLo0;
            c[Cop0Reg::EntryLo1] = e.entryLo1;
        } else {
            e = {c[Cop0Reg::PageMask], c[Cop0Reg::EntryHi], c[Cop0Reg::EntryLo0], c[Cop0Reg::EntryLo1]};
        }
        break;
    }
    case Op::Tlbp: {
        const std::uint32_t hi = c[Cop0Reg::EntryHi];
        std::uint32_t result = 0x80000000u; // P: probe failed
        for (std::uint32_t n = 0; n < ee::kTlbEntries; ++n) {
            const ee::TlbEntry& e = c.tlb[n];
            const std::uint32_t vpnMask = ~(e.pageMask | 0x1FFFu);
            const bool global = (e.entryLo0 & e.entryLo1 & 1u) != 0;
            if (((e.entryHi ^ hi) & vpnMask) == 0 && (global || ((e.entryHi ^ hi) & 0xFFu) == 0)) {
                result = n;
                break;
            }
        }
        c[Cop0Reg::Index] = result;
        break;
    }
    case Op::Cache:
        break; // no caches are modelled; the interpreter decodes from memory on every fetch
    default:
        return Outcome::unimplemented("COP0 op not handled");
    }
    return {};
}

// --- COP1 (FPU) ---------------------------------------------------------------------------------

void Executor::fpuArith(std::uint32_t& dst, const ps2f::Result& r) noexcept
{
    std::uint32_t& f = s_.fpu.fcr31;
    f &= ~(ee::fcr31::O | ee::fcr31::U);
    if (r.overflow) f |= ee::fcr31::O | ee::fcr31::SO;
    if (r.underflow) f |= ee::fcr31::U | ee::fcr31::SU;
    dst = r.bits;
}

Outcome Executor::fpu()
{
    ee::FpuState& f = s_.fpu;
    // COP1 register fields: ft = rt, fs = rd, fd = sa.
    const std::uint32_t fs = f.fpr[i_.rd];
    const std::uint32_t ft = f.fpr[i_.rt];
    std::uint32_t& fd = f.fpr[i_.sa];
    using namespace ee::fcr31;

    switch (i_.op) {
    case Op::Mfc1: setRt(sext32(fs)); break;
    case Op::Mtc1: f.fpr[i_.rd] = rt32(); break;
    case Op::Cfc1: setRt(sext32(i_.rd == 0 ? f.fcr0 : (i_.rd == 31 ? f.fcr31 : 0u))); break;
    case Op::Ctc1: if (i_.rd == 31) f.fcr31 = rt32(); break;

    case Op::Bc1f: case Op::Bc1fl: return branchIf((f.fcr31 & C) == 0);
    case Op::Bc1t: case Op::Bc1tl: return branchIf((f.fcr31 & C) != 0);

    case Op::AddS: fpuArith(fd, ps2f::add(fs, ft)); break;
    case Op::SubS: fpuArith(fd, ps2f::sub(fs, ft)); break;
    case Op::MulS: fpuArith(fd, ps2f::mul(fs, ft)); break;
    case Op::MaddS: fpuArith(fd, ps2f::madd(f.acc, fs, ft)); break;
    case Op::MsubS: fpuArith(fd, ps2f::msub(f.acc, fs, ft)); break;
    case Op::AddaS: fpuArith(f.acc, ps2f::add(fs, ft)); break;
    case Op::SubaS: fpuArith(f.acc, ps2f::sub(fs, ft)); break;
    case Op::MulaS: fpuArith(f.acc, ps2f::mul(fs, ft)); break;
    case Op::MaddaS: fpuArith(f.acc, ps2f::madd(f.acc, fs, ft)); break;
    case Op::MsubaS: fpuArith(f.acc, ps2f::msub(f.acc, fs, ft)); break;

    case Op::DivS:
        // Divide by zero: D (x/0) or I (0/0), result +/-max with the XOR of the signs. Otherwise
        // the quotient is clamped without touching O/U (as PCSX2 models it).
        if (ps2f::isZero(ft)) {
            f.fcr31 |= ps2f::isZero(fs) ? (I | SI) : (D | SD);
            fd = ((fs ^ ft) & ps2f::kSignBit) | ps2f::kMaxMagnitude;
        } else {
            fd = ps2f::div(fs, ft).bits;
        }
        break;
    case Op::SqrtS:
        f.fcr31 &= ~(I | D);
        if (ps2f::isNegative(ft) && !ps2f::isZero(ft)) f.fcr31 |= I | SI;
        fd = ps2f::isZero(ft) ? 0u : ps2f::sqrtAbs(ft).bits;
        break;
    case Op::RsqrtS:
        f.fcr31 &= ~(I | D);
        if (ps2f::isNegative(ft)) f.fcr31 |= I | SI;
        if (ps2f::isZero(ft)) {
            f.fcr31 |= ps2f::isZero(fs) ? (I | SI) : (D | SD);
            fd = (fs & ps2f::kSignBit) | ps2f::kMaxMagnitude;
        } else {
            fd = ps2f::rsqrtAbs(fs, ft).bits;
        }
        break;

    case Op::AbsS: fd = fs & ~ps2f::kSignBit; f.fcr31 &= ~(O | U); break;
    case Op::NegS: fd = fs ^ ps2f::kSignBit; f.fcr31 &= ~(O | U); break;
    case Op::MovS: fd = fs; break;
    case Op::MaxS: fd = ps2f::maxBits(fs, ft); f.fcr31 &= ~(O | U); break;
    case Op::MinS: fd = ps2f::minBits(fs, ft); f.fcr31 &= ~(O | U); break;
    case Op::CvtWS: fd = ps2f::toFixed(fs, 0); break;
    case Op::CvtSW: fd = ps2f::fromFixed(fs, 0); break;

    case Op::CFS: f.fcr31 &= ~C; break;
    case Op::CEqS: case Op::CLtS: case Op::CLeS: {
        const int cmp = ps2f::compare(fs, ft);
        const bool cond = i_.op == Op::CEqS ? cmp == 0 : (i_.op == Op::CLtS ? cmp < 0 : cmp <= 0);
        f.fcr31 = cond ? (f.fcr31 | C) : (f.fcr31 & ~C);
        break;
    }
    default:
        return Outcome::unimplemented("FPU op not handled");
    }
    return {};
}

StepResult toStepResult(const ee::EEState& s, const mips::Instruction& insn, const Outcome& o) noexcept
{
    StepResult r;
    r.reason = o.stop;
    r.exception = o.exception;
    r.pc = s.pc;
    r.badVAddr = o.badVAddr;
    r.delaySlot = s.inDelaySlot != 0;
    r.op = insn.op;
    r.detail = o.detail;
    return r;
}

} // namespace

// --- Public API -------------------------------------------------------------------------------

Interpreter::Interpreter(ee::EEState& state, runtime::GuestMemory& memory, Environment env, Options options)
    : state_(state), memory_(memory), env_(std::move(env)), options_(options)
{
}

StepResult Interpreter::execute(const mips::Instruction& insn)
{
    ee::EEState& s = state_;
    if (insn.has(mips::kDelaySlot) && s.inDelaySlot != 0) {
        Outcome o = Outcome::unimplemented("branch or jump in a delay slot");
        o.stop = StopReason::BranchInDelaySlot;
        const StepResult r = toStepResult(s, insn, o);
        s.exitReason = static_cast<std::uint32_t>(r.reason);
        return r;
    }

    const Outcome o = Executor(s, Bus{memory_}, env_, insn).run();
    if (o.stop != StopReason::None) {
        // Precise: nothing was written (every write happens after the last fault check), except a
        // $zero/$vf0/$vi0 write that enforceHardwired() undoes.
        s.enforceHardwired();
        StepResult r = toStepResult(s, insn, o);
        if (o.stop == StopReason::Exception && options_.deliverExceptions) {
            enterException(s, o.exception, o.badVAddr, o.coprocessor);
            r.delivered = true;
            r.reason = StopReason::None;
        }
        s.exitReason = static_cast<std::uint32_t>(r.reason);
        return r;
    }

    const std::uint32_t pc = s.pc;
    switch (o.flow) {
    case Flow::Next:
        s.pc = s.nextPc;
        s.nextPc = s.pc + 4u;
        s.inDelaySlot = 0;
        break;
    case Flow::BranchTaken:
        s.pc = pc + 4u;
        s.nextPc = o.target;
        s.inDelaySlot = 1;
        break;
    case Flow::BranchNotTaken:
        s.pc = pc + 4u;
        s.nextPc = pc + 8u;
        s.inDelaySlot = 1;
        break;
    case Flow::LikelyNotTaken: // the delay slot is annulled
        s.pc = pc + 8u;
        s.nextPc = pc + 12u;
        s.inDelaySlot = 0;
        break;
    case Flow::Eret: // no delay slot
        s.pc = o.target;
        s.nextPc = o.target + 4u;
        s.inDelaySlot = 0;
        break;
    }
    s.enforceHardwired();
    ++s.retired;
    s.exitReason = static_cast<std::uint32_t>(StopReason::None);
    StepResult r;
    r.pc = pc;
    r.op = insn.op;
    return r;
}

StepResult Interpreter::step()
{
    ee::EEState& s = state_;
    const std::uint32_t pc = s.pc;
    Outcome fetch;
    std::uint32_t word = 0;
    if ((pc & 3u) != 0) {
        fetch = Outcome::fault(ExcCode::AdEL, pc, "misaligned instruction fetch");
    } else {
        const runtime::AccessResult r = memory_.read32(pc, &word);
        if (!r.ok()) fetch = Outcome::fault(ExcCode::TLBL, pc, "instruction fetch from unmapped address");
    }
    if (fetch.stop != StopReason::None) {
        StepResult r = toStepResult(s, mips::Instruction{}, fetch);
        if (options_.deliverExceptions) {
            enterException(s, fetch.exception, fetch.badVAddr);
            r.delivered = true;
            r.reason = StopReason::None;
        }
        s.exitReason = static_cast<std::uint32_t>(r.reason);
        return r;
    }
    return execute(mips::decode(word, pc));
}

StepResult Interpreter::run(std::uint64_t maxInstructions)
{
    StepResult r;
    for (std::uint64_t n = 0; n < maxInstructions; ++n) {
        r = step();
        if (!r.ok()) break;
    }
    return r;
}

void enterException(ee::EEState& s, ee::ExcCode code, std::uint32_t badVAddr, unsigned coprocessor) noexcept
{
    using ee::Cop0Reg;
    std::uint32_t& status = s.cop0[Cop0Reg::Status];
    std::uint32_t& cause = s.cop0[Cop0Reg::Cause];
    const bool wasExl = (status & ee::status::EXL) != 0;

    cause = (cause & ~(ee::cause::EXCCODE_MASK | ee::cause::CE_MASK)) |
            (static_cast<std::uint32_t>(code) << ee::cause::EXCCODE_SHIFT) |
            ((coprocessor & 3u) << ee::cause::CE_SHIFT);
    if (!wasExl) {
        if (s.inDelaySlot != 0) {
            s.cop0[Cop0Reg::EPC] = s.pc - 4u; // the branch
            cause |= ee::cause::BD;
        } else {
            s.cop0[Cop0Reg::EPC] = s.pc;
            cause &= ~ee::cause::BD;
        }
    }
    switch (code) {
    case ExcCode::AdEL: case ExcCode::AdES: case ExcCode::TLBL: case ExcCode::TLBS: case ExcCode::Mod:
        s.cop0[Cop0Reg::BadVAddr] = badVAddr;
        break;
    default:
        break;
    }
    status |= ee::status::EXL;

    std::uint32_t offset = 0x180u;
    if ((code == ExcCode::TLBL || code == ExcCode::TLBS) && !wasExl) offset = 0x000u; // TLB refill
    if (code == ExcCode::Int) offset = 0x200u;
    const std::uint32_t base = (status & ee::status::BEV) != 0 ? 0xBFC00200u : 0x80000000u;
    s.pc = base + offset;
    s.nextPc = s.pc + 4u;
    s.inDelaySlot = 0;
}

} // namespace p3fes::interp
