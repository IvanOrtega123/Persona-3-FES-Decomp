// COP2: EE <-> VU0 transfers and VU0 macro-mode operations. Semantics and their sources are in
// docs/interpreter.md ("VU0 macro mode"). Macro-mode instructions complete immediately here: the
// MAC/status/clip flags and Q are visible to the next instruction (no VU pipeline is modelled).
#include "detail.hpp"
#include "p3fes/interp/ps2_float.hpp"

#include <array>
#include <cstring>

namespace p3fes::interp::detail {
namespace {

using ee::GuestVector;
using ee::Vu0Ctrl;
using mips::Op;

constexpr unsigned kStatus = static_cast<unsigned>(Vu0Ctrl::Status);
constexpr unsigned kMac = static_cast<unsigned>(Vu0Ctrl::MAC);
constexpr unsigned kClip = static_cast<unsigned>(Vu0Ctrl::Clipping);
constexpr unsigned kR = static_cast<unsigned>(Vu0Ctrl::R);
constexpr unsigned kI = static_cast<unsigned>(Vu0Ctrl::I);
constexpr unsigned kQ = static_cast<unsigned>(Vu0Ctrl::Q);
constexpr unsigned kCmsar0 = static_cast<unsigned>(Vu0Ctrl::CMSAR0);

// Status flag bits (VU User's Manual): Z S U O I D, then sticky ZS SS US OS IS DS.
constexpr std::uint32_t kStatI = 1u << 4;
constexpr std::uint32_t kStatD = 1u << 5;
constexpr std::uint32_t kStatIS = 1u << 10;
constexpr std::uint32_t kStatDS = 1u << 11;

enum class Arith : std::uint8_t { Add, Sub, Mul, Madd, Msub, Max, Min };
enum class Operand : std::uint8_t { Ft, Bc, Q, I };

struct VuForm {
    Arith arith;
    Operand operand;
    bool toAcc;
};

bool vuForm(Op op, VuForm& f) noexcept
{
    using A = Arith;
    using O = Operand;
    switch (op) {
    case Op::Vadd: f = {A::Add, O::Ft, false}; return true;
    case Op::VaddBc: f = {A::Add, O::Bc, false}; return true;
    case Op::VaddQ: f = {A::Add, O::Q, false}; return true;
    case Op::VaddI: f = {A::Add, O::I, false}; return true;
    case Op::Vsub: f = {A::Sub, O::Ft, false}; return true;
    case Op::VsubBc: f = {A::Sub, O::Bc, false}; return true;
    case Op::VsubQ: f = {A::Sub, O::Q, false}; return true;
    case Op::VsubI: f = {A::Sub, O::I, false}; return true;
    case Op::Vmul: f = {A::Mul, O::Ft, false}; return true;
    case Op::VmulBc: f = {A::Mul, O::Bc, false}; return true;
    case Op::VmulQ: f = {A::Mul, O::Q, false}; return true;
    case Op::VmulI: f = {A::Mul, O::I, false}; return true;
    case Op::Vmadd: f = {A::Madd, O::Ft, false}; return true;
    case Op::VmaddBc: f = {A::Madd, O::Bc, false}; return true;
    case Op::VmaddQ: f = {A::Madd, O::Q, false}; return true;
    case Op::VmaddI: f = {A::Madd, O::I, false}; return true;
    case Op::Vmsub: f = {A::Msub, O::Ft, false}; return true;
    case Op::VmsubBc: f = {A::Msub, O::Bc, false}; return true;
    case Op::VmsubQ: f = {A::Msub, O::Q, false}; return true;
    case Op::VmsubI: f = {A::Msub, O::I, false}; return true;
    case Op::Vmax: f = {A::Max, O::Ft, false}; return true;
    case Op::VmaxBc: f = {A::Max, O::Bc, false}; return true;
    case Op::VmaxI: f = {A::Max, O::I, false}; return true;
    case Op::Vmini: f = {A::Min, O::Ft, false}; return true;
    case Op::VminiBc: f = {A::Min, O::Bc, false}; return true;
    case Op::VminiI: f = {A::Min, O::I, false}; return true;
    case Op::Vadda: f = {A::Add, O::Ft, true}; return true;
    case Op::VaddaBc: f = {A::Add, O::Bc, true}; return true;
    case Op::VaddaQ: f = {A::Add, O::Q, true}; return true;
    case Op::VaddaI: f = {A::Add, O::I, true}; return true;
    case Op::Vsuba: f = {A::Sub, O::Ft, true}; return true;
    case Op::VsubaBc: f = {A::Sub, O::Bc, true}; return true;
    case Op::VsubaQ: f = {A::Sub, O::Q, true}; return true;
    case Op::VsubaI: f = {A::Sub, O::I, true}; return true;
    case Op::Vmula: f = {A::Mul, O::Ft, true}; return true;
    case Op::VmulaBc: f = {A::Mul, O::Bc, true}; return true;
    case Op::VmulaQ: f = {A::Mul, O::Q, true}; return true;
    case Op::VmulaI: f = {A::Mul, O::I, true}; return true;
    case Op::Vmadda: f = {A::Madd, O::Ft, true}; return true;
    case Op::VmaddaBc: f = {A::Madd, O::Bc, true}; return true;
    case Op::VmaddaQ: f = {A::Madd, O::Q, true}; return true;
    case Op::VmaddaI: f = {A::Madd, O::I, true}; return true;
    case Op::Vmsuba: f = {A::Msub, O::Ft, true}; return true;
    case Op::VmsubaBc: f = {A::Msub, O::Bc, true}; return true;
    case Op::VmsubaQ: f = {A::Msub, O::Q, true}; return true;
    case Op::VmsubaI: f = {A::Msub, O::I, true}; return true;
    default: return false;
    }
}

class Cop2 {
public:
    Cop2(ee::EEState& s, Bus bus, Environment& env, const mips::Instruction& i) noexcept
        : s_(s), v_(s.vu0), bus_(bus), env_(env), i_(i)
    {
    }

    Outcome run();

private:
    // Macro-mode fields: ft = bits 20..16, fs = 15..11, fd = 10..6, dest = 24..21 (x = bit 24).
    unsigned ft() const noexcept { return i_.rt; }
    unsigned fs() const noexcept { return i_.rd; }
    unsigned fd() const noexcept { return i_.sa; }
    unsigned dest() const noexcept { return (i_.word >> 21) & 0xFu; }
    unsigned fsf() const noexcept { return (i_.word >> 21) & 3u; }
    unsigned ftf() const noexcept { return (i_.word >> 23) & 3u; }
    static bool laneOn(unsigned dest, unsigned lane) noexcept { return (dest & (8u >> lane)) != 0; }

    void setVi(unsigned index, std::uint32_t value) noexcept
    {
        if ((index & 15u) != 0) v_.ccr[index & 15u] = value & 0xFFFFu;
    }
    std::uint16_t vi(unsigned index) const noexcept { return v_.vi(index & 15u); }

    // Stores a lane result, updating the MAC nibbles for that lane (x = bit 3 of each nibble).
    std::uint32_t macLane(const ps2f::Result& r, unsigned lane, std::uint32_t& mac) const noexcept;
    void commitFlags(std::uint32_t mac) noexcept;

    Outcome fmac(const VuForm& form);
    Outcome vuMemory(std::uint32_t& viIndexValue, bool store, bool increment, unsigned vfIndex, unsigned viIndex);
    std::uint8_t* vu0Quad(std::uint32_t viValue) noexcept
    {
        return env_.vu0Data.data() + ((viValue * 16u) & (kVu0DataSize - 16u));
    }

    ee::EEState& s_;
    ee::Vu0State& v_;
    Bus bus_;
    Environment& env_;
    const mips::Instruction& i_;
};

std::uint32_t Cop2::macLane(const ps2f::Result& r, unsigned lane, std::uint32_t& mac) const noexcept
{
    const unsigned shift = 3u - lane;
    const bool negative = ps2f::isNegative(r.bits);
    if (negative) mac |= 0x0010u << shift;
    if (r.overflow) {
        mac |= 0x1000u << shift;
    } else if (r.underflow) {
        mac |= (0x0100u | 0x0001u) << shift;
    } else if (ps2f::isZero(r.bits)) {
        mac |= 0x0001u << shift;
    }
    return r.bits;
}

void Cop2::commitFlags(std::uint32_t mac) noexcept
{
    v_.ccr[kMac] = mac;
    std::uint32_t current = 0;
    if ((mac & 0x000Fu) != 0) current |= 1u; // Z
    if ((mac & 0x00F0u) != 0) current |= 2u; // S
    if ((mac & 0x0F00u) != 0) current |= 4u; // U
    if ((mac & 0xF000u) != 0) current |= 8u; // O
    std::uint32_t& status = v_.ccr[kStatus];
    status = (status & ~0xFu) | current | (current << 6);
}

Outcome Cop2::fmac(const VuForm& form)
{
    const GuestVector a = v_.vf[fs()];
    const GuestVector b = v_.vf[ft()];
    const GuestVector acc = v_.acc;
    const unsigned d = dest();
    const unsigned bc = i_.word & 3u;
    GuestVector& out = form.toAcc ? v_.acc : v_.vf[fd()];
    GuestVector result = out;
    std::uint32_t mac = 0;
    const bool setsFlags = form.arith != Arith::Max && form.arith != Arith::Min;

    for (unsigned lane = 0; lane < 4; ++lane) {
        if (!laneOn(d, lane)) continue;
        std::uint32_t y = 0;
        switch (form.operand) {
        case Operand::Ft: y = b.f[lane]; break;
        case Operand::Bc: y = b.f[bc]; break;
        case Operand::Q: y = v_.ccr[kQ]; break;
        case Operand::I: y = v_.ccr[kI]; break;
        }
        const std::uint32_t x = a.f[lane];
        switch (form.arith) {
        case Arith::Add: result.f[lane] = macLane(ps2f::add(x, y), lane, mac); break;
        case Arith::Sub: result.f[lane] = macLane(ps2f::sub(x, y), lane, mac); break;
        case Arith::Mul: result.f[lane] = macLane(ps2f::mul(x, y), lane, mac); break;
        case Arith::Madd: result.f[lane] = macLane(ps2f::madd(acc.f[lane], x, y), lane, mac); break;
        case Arith::Msub: result.f[lane] = macLane(ps2f::msub(acc.f[lane], x, y), lane, mac); break;
        case Arith::Max: result.f[lane] = ps2f::maxBits(x, y); break;
        case Arith::Min: result.f[lane] = ps2f::minBits(x, y); break;
        }
    }
    out = result;
    if (setsFlags) commitFlags(mac);
    return {};
}

Outcome Cop2::vuMemory(std::uint32_t& viValue, bool store, bool increment, unsigned vfIndex, unsigned viIndex)
{
    if (env_.vu0Data.size() < kVu0DataSize) {
        return Outcome::unimplemented("VU0 data memory not provided");
    }
    std::uint32_t index = viValue;
    if (!increment) index = (index - 1u) & 0xFFFFu; // pre-decrement
    std::uint8_t* quad = vu0Quad(index);
    const unsigned d = dest();
    for (unsigned lane = 0; lane < 4; ++lane) {
        if (!laneOn(d, lane)) continue;
        if (store) std::memcpy(quad + lane * 4u, &v_.vf[vfIndex].f[lane], 4);
        else std::memcpy(&v_.vf[vfIndex].f[lane], quad + lane * 4u, 4);
    }
    setVi(viIndex, increment ? index + 1u : index);
    return {};
}

Outcome Cop2::run()
{
    VuForm form{};
    if (vuForm(i_.op, form)) {
        return fmac(form);
    }

    const unsigned d = dest();
    switch (i_.op) {
    // --- Transfers ---------------------------------------------------------------------------
    case Op::Qmfc2: { // 128-bit vf -> GPR
        const GuestVector& src = v_.vf[i_.rd];
        ee::GuestGpr& g = s_.gpr[i_.rt];
        std::memcpy(g.ud, src.f, 16);
        break;
    }
    case Op::Qmtc2: std::memcpy(v_.vf[i_.rd].f, s_.gpr[i_.rt].ud, 16); break;
    case Op::Cfc2: {
        const std::uint32_t value = v_.ccr[i_.rd];
        s_.gpr[i_.rt].ud[0] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(value)));
        break;
    }
    case Op::Ctc2: {
        const std::uint32_t value = static_cast<std::uint32_t>(s_.gpr[i_.rt].ud[0]);
        const unsigned reg = i_.rd;
        if (reg < 16) {
            setVi(reg, value);
        } else {
            switch (reg) {
            case kStatus: v_.ccr[kStatus] = (v_.ccr[kStatus] & 0x3Fu) | (value & 0xFC0u); break; // sticky bits only
            case kMac: break;                                                                     // read-only
            case kClip: v_.ccr[kClip] = value & 0xFFFFFFu; break;
            case kR: v_.ccr[kR] = (value & 0x7FFFFFu) | ee::kFloatOne; break;
            case kI: case kQ: v_.ccr[reg] = value; break;
            case kCmsar0: v_.ccr[kCmsar0] = value & 0xFFFFu; break;
            case static_cast<unsigned>(Vu0Ctrl::TPC):
            case static_cast<unsigned>(Vu0Ctrl::FBRST):
            case static_cast<unsigned>(Vu0Ctrl::VPU_STAT):
            case static_cast<unsigned>(Vu0Ctrl::CMSAR1):
                if (!env_.vu0ControlWrite || !env_.vu0ControlWrite(reg, value)) {
                    return Outcome::unimplemented("ctc2 to a VU control register with side effects");
                }
                v_.ccr[reg] = value;
                break;
            default: break; // reserved registers: writes ignored
            }
        }
        break;
    }
    case Op::Lqc2: {
        runtime::U128 q;
        const std::uint32_t addr = static_cast<std::uint32_t>(s_.gpr[i_.rs].ud[0]) + static_cast<std::uint32_t>(i_.simm);
        if ((addr & 15u) != 0) return Outcome::fault(ee::ExcCode::AdEL, addr, "misaligned lqc2");
        Outcome o = bus_.read128(addr, q);
        if (o.stop == StopReason::None) std::memcpy(v_.vf[i_.rt].f, &q, 16);
        return o;
    }
    case Op::Sqc2: {
        const std::uint32_t addr = static_cast<std::uint32_t>(s_.gpr[i_.rs].ud[0]) + static_cast<std::uint32_t>(i_.simm);
        if ((addr & 15u) != 0) return Outcome::fault(ee::ExcCode::AdES, addr, "misaligned sqc2");
        runtime::U128 q;
        std::memcpy(&q, v_.vf[i_.rt].f, 16);
        return bus_.write128(addr, q);
    }
    case Op::Bc2f: case Op::Bc2t: case Op::Bc2fl: case Op::Bc2tl: {
        const bool busy = env_.cpcond2 ? env_.cpcond2() : false;
        const bool taken = (i_.op == Op::Bc2t || i_.op == Op::Bc2tl) ? busy : !busy;
        return Outcome::branch(taken, i_.has(mips::kLikely), *mips::directTarget(i_));
    }

    // --- Moves and conversions ------------------------------------------------------------------
    case Op::Vmove: case Op::Vmr32: case Op::Vabs:
    case Op::Vitof0: case Op::Vitof4: case Op::Vitof12: case Op::Vitof15:
    case Op::Vftoi0: case Op::Vftoi4: case Op::Vftoi12: case Op::Vftoi15: {
        const GuestVector src = v_.vf[fs()];
        GuestVector& dst = v_.vf[ft()];
        for (unsigned lane = 0; lane < 4; ++lane) {
            if (!laneOn(d, lane)) continue;
            const std::uint32_t x = src.f[lane];
            std::uint32_t r = x;
            switch (i_.op) {
            case Op::Vmr32: r = src.f[(lane + 1u) & 3u]; break;
            case Op::Vabs: r = x & ~ps2f::kSignBit; break;
            case Op::Vitof0: r = ps2f::fromFixed(x, 0); break;
            case Op::Vitof4: r = ps2f::fromFixed(x, 4); break;
            case Op::Vitof12: r = ps2f::fromFixed(x, 12); break;
            case Op::Vitof15: r = ps2f::fromFixed(x, 15); break;
            case Op::Vftoi0: r = ps2f::toFixed(x, 0); break;
            case Op::Vftoi4: r = ps2f::toFixed(x, 4); break;
            case Op::Vftoi12: r = ps2f::toFixed(x, 12); break;
            case Op::Vftoi15: r = ps2f::toFixed(x, 15); break;
            default: break;
            }
            dst.f[lane] = r;
        }
        break;
    }

    // vopmula/vopmsub: outer product on x, y, z (w is not written).
    case Op::Vopmula: case Op::Vopmsub: {
        const GuestVector a = v_.vf[fs()];
        const GuestVector b = v_.vf[ft()];
        const GuestVector acc = v_.acc;
        GuestVector& out = i_.op == Op::Vopmula ? v_.acc : v_.vf[fd()];
        GuestVector result = out;
        std::uint32_t mac = 0;
        for (unsigned lane = 0; lane < 3; ++lane) {
            const unsigned l1 = (lane + 1u) % 3u;
            const unsigned l2 = (lane + 2u) % 3u;
            const ps2f::Result r = i_.op == Op::Vopmula ? ps2f::mul(a.f[l1], b.f[l2]) : ps2f::msub(acc.f[lane], a.f[l1], b.f[l2]);
            result.f[lane] = macLane(r, lane, mac);
        }
        out = result;
        commitFlags(mac);
        break;
    }

    case Op::Vclipw: {
        // Six judgements of x, y, z against |w|, shifted into the 24-bit clip flag. A denormal w
        // compares as the largest denormal (PCSX2's model; docs/interpreter.md).
        const GuestVector a = v_.vf[fs()];
        const std::uint32_t wBits = v_.vf[ft()].f[3];
        const auto w = static_cast<std::int32_t>((wBits & 0x7F800000u) != 0 ? (wBits & 0x7FFFFFFFu) : 0x007FFFFFu);
        std::uint32_t clip = (v_.ccr[kClip] << 6) & 0xFFFFFFu;
        for (unsigned lane = 0; lane < 3; ++lane) {
            if (static_cast<std::int32_t>(a.f[lane]) > w) clip |= 1u << (lane * 2);                  // +
            if (static_cast<std::int32_t>(a.f[lane] ^ ps2f::kSignBit) > w) clip |= 2u << (lane * 2); // -
        }
        v_.ccr[kClip] = clip;
        break;
    }

    // --- FDIV: Q = ... ---------------------------------------------------------------------------
    case Op::Vdiv: case Op::Vsqrt: case Op::Vrsqrt: {
        const std::uint32_t x = v_.vf[fs()].f[fsf()];
        const std::uint32_t y = v_.vf[ft()].f[ftf()];
        std::uint32_t status = v_.ccr[kStatus] & ~(kStatI | kStatD);
        std::uint32_t q = 0;
        if (i_.op == Op::Vsqrt) {
            if (ps2f::isNegative(y) && !ps2f::isZero(y)) status |= kStatI | kStatIS;
            q = ps2f::isZero(y) ? 0u : ps2f::sqrtAbs(y).bits;
        } else if (ps2f::isZero(y)) {
            status |= ps2f::isZero(x) ? (kStatI | kStatIS) : (kStatD | kStatDS);
            const std::uint32_t sign = i_.op == Op::Vdiv ? ((x ^ y) & ps2f::kSignBit) : (x & ps2f::kSignBit);
            q = sign | ps2f::kMaxMagnitude;
        } else if (i_.op == Op::Vdiv) {
            q = ps2f::div(x, y).bits;
        } else {
            if (ps2f::isNegative(y)) status |= kStatI | kStatIS;
            q = ps2f::rsqrtAbs(x, y).bits;
        }
        v_.ccr[kStatus] = status;
        v_.ccr[kQ] = q;
        break;
    }
    case Op::Vwaitq: case Op::Vnop: break;

    // --- Integer unit --------------------------------------------------------------------------
    // VuIdIsIt: id = fd field, is = fs field, it = ft field.
    case Op::Viadd: setVi(fd(), vi(fs()) + vi(ft())); break;
    case Op::Visub: setVi(fd(), vi(fs()) - vi(ft())); break;
    case Op::Viand: setVi(fd(), vi(fs()) & vi(ft())); break;
    case Op::Vior: setVi(fd(), vi(fs()) | vi(ft())); break;
    case Op::Viaddi: {
        const std::uint32_t imm5 = i_.sa;
        const std::uint32_t imm = (imm5 & 0x10u) != 0 ? (imm5 | 0xFFFFFFE0u) : imm5;
        setVi(ft(), vi(fs()) + imm);
        break;
    }
    case Op::Vmtir: setVi(ft(), v_.vf[fs()].f[fsf()] & 0xFFFFu); break;
    case Op::Vmfir: {
        const auto value = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(vi(fs()))));
        for (unsigned lane = 0; lane < 4; ++lane) {
            if (laneOn(d, lane)) v_.vf[ft()].f[lane] = value;
        }
        break;
    }
    case Op::Vilwr: case Op::Viswr: {
        if (env_.vu0Data.size() < kVu0DataSize) return Outcome::unimplemented("VU0 data memory not provided");
        std::uint8_t* quad = vu0Quad(vi(fs()));
        for (unsigned lane = 0; lane < 4; ++lane) {
            if (!laneOn(d, lane)) continue;
            if (i_.op == Op::Viswr) {
                const std::uint32_t word = vi(ft());
                std::memcpy(quad + lane * 4u, &word, 4);
            } else {
                std::uint16_t half = 0;
                std::memcpy(&half, quad + lane * 4u, 2);
                setVi(ft(), half);
            }
        }
        break;
    }
    case Op::Vlqi: { std::uint32_t value = vi(fs()); return vuMemory(value, false, true, ft(), fs()); }
    case Op::Vlqd: { std::uint32_t value = vi(fs()); return vuMemory(value, false, false, ft(), fs()); }
    case Op::Vsqi: { std::uint32_t value = vi(ft()); return vuMemory(value, true, true, fs(), ft()); }
    case Op::Vsqd: { std::uint32_t value = vi(ft()); return vuMemory(value, true, false, fs(), ft()); }

    // --- Random number unit ---------------------------------------------------------------------
    case Op::Vrinit: v_.ccr[kR] = ee::kFloatOne | (v_.vf[fs()].f[fsf()] & 0x7FFFFFu); break;
    case Op::Vrxor: v_.ccr[kR] = ee::kFloatOne | ((v_.ccr[kR] ^ v_.vf[fs()].f[fsf()]) & 0x7FFFFFu); break;
    case Op::Vrnext: case Op::Vrget: {
        if (i_.op == Op::Vrnext) {
            // 23-bit LFSR step as modelled by PCSX2 (taps at bits 4 and 22); unverified.
            std::uint32_t r = v_.ccr[kR];
            const std::uint32_t feedback = ((r >> 4) ^ (r >> 22)) & 1u;
            r = (r << 1) ^ feedback;
            v_.ccr[kR] = (r & 0x7FFFFFu) | ee::kFloatOne;
        }
        for (unsigned lane = 0; lane < 4; ++lane) {
            if (laneOn(d, lane)) v_.vf[ft()].f[lane] = v_.ccr[kR];
        }
        break;
    }

    // --- Microprogram calls -----------------------------------------------------------------------
    case Op::Vcallms: case Op::Vcallmsr: {
        const std::uint32_t address = i_.op == Op::Vcallms ? ((i_.word >> 6) & 0x7FFFu) * 8u : (v_.ccr[kCmsar0] & 0xFFFFu) * 8u;
        if (!env_.vu0CallMicro || !env_.vu0CallMicro(address)) {
            return Outcome::unimplemented("vcallms: VU0 microprograms are not supported yet");
        }
        break;
    }

    default:
        return Outcome::unimplemented("COP2 op not handled");
    }
    return {};
}

} // namespace

Outcome executeCop2(ee::EEState& state, Bus bus, Environment& env, const mips::Instruction& insn)
{
    return Cop2(state, bus, env, insn).run();
}

} // namespace p3fes::interp::detail
