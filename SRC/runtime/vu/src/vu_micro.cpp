#include "p3fes/vu/vu_micro.hpp"

#include "p3fes/interp/ps2_float.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace p3fes::vu {
namespace ps2f = interp::ps2f;
namespace {

constexpr std::uint32_t kStatI = 1u << 4, kStatD = 1u << 5;
constexpr unsigned kFmacLatency = 4;

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

bool laneOn(unsigned dest, unsigned lane) noexcept { return (dest & (8u >> lane)) != 0; }

enum class Arith : std::uint8_t { Add, Sub, Mul, Madd, Msub, Max, Min };
enum class Operand : std::uint8_t { Ft, Bc, Q, I };

struct Form {
    Arith arith;
    Operand operand;
    bool toAcc;
};

// Upper opcodes (bits 5:0) below 0x3C.
bool upperForm(unsigned op, Form& f) noexcept
{
    using A = Arith;
    using O = Operand;
    if (op < 0x1C) {
        static constexpr A kBc[7] = {A::Add, A::Sub, A::Madd, A::Msub, A::Max, A::Min, A::Mul};
        f = {kBc[op >> 2], O::Bc, false};
        return true;
    }
    switch (op) {
    case 0x1C: f = {A::Mul, O::Q, false}; return true;
    case 0x1D: f = {A::Max, O::I, false}; return true;
    case 0x1E: f = {A::Mul, O::I, false}; return true;
    case 0x1F: f = {A::Min, O::I, false}; return true;
    case 0x20: f = {A::Add, O::Q, false}; return true;
    case 0x21: f = {A::Madd, O::Q, false}; return true;
    case 0x22: f = {A::Add, O::I, false}; return true;
    case 0x23: f = {A::Madd, O::I, false}; return true;
    case 0x24: f = {A::Sub, O::Q, false}; return true;
    case 0x25: f = {A::Msub, O::Q, false}; return true;
    case 0x26: f = {A::Sub, O::I, false}; return true;
    case 0x27: f = {A::Msub, O::I, false}; return true;
    case 0x28: f = {A::Add, O::Ft, false}; return true;
    case 0x29: f = {A::Madd, O::Ft, false}; return true;
    case 0x2A: f = {A::Mul, O::Ft, false}; return true;
    case 0x2B: f = {A::Max, O::Ft, false}; return true;
    case 0x2C: f = {A::Sub, O::Ft, false}; return true;
    case 0x2D: f = {A::Msub, O::Ft, false}; return true;
    case 0x2F: f = {A::Min, O::Ft, false}; return true;
    default: return false;
    }
}

// Upper special opcodes ((bits 10:6) << 2 | bits 1:0) that write ACC.
bool upperAccForm(unsigned op, Form& f) noexcept
{
    using A = Arith;
    using O = Operand;
    switch (op) {
    case 0x00: case 0x01: case 0x02: case 0x03: f = {A::Add, O::Bc, true}; return true;
    case 0x04: case 0x05: case 0x06: case 0x07: f = {A::Sub, O::Bc, true}; return true;
    case 0x08: case 0x09: case 0x0A: case 0x0B: f = {A::Madd, O::Bc, true}; return true;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: f = {A::Msub, O::Bc, true}; return true;
    case 0x18: case 0x19: case 0x1A: case 0x1B: f = {A::Mul, O::Bc, true}; return true;
    case 0x1C: f = {A::Mul, O::Q, true}; return true;
    case 0x1E: f = {A::Mul, O::I, true}; return true;
    case 0x20: f = {A::Add, O::Q, true}; return true;
    case 0x21: f = {A::Madd, O::Q, true}; return true;
    case 0x22: f = {A::Add, O::I, true}; return true;
    case 0x23: f = {A::Madd, O::I, true}; return true;
    case 0x24: f = {A::Sub, O::Q, true}; return true;
    case 0x25: f = {A::Msub, O::Q, true}; return true;
    case 0x26: f = {A::Sub, O::I, true}; return true;
    case 0x27: f = {A::Msub, O::I, true}; return true;
    case 0x28: f = {A::Add, O::Ft, true}; return true;
    case 0x29: f = {A::Madd, O::Ft, true}; return true;
    case 0x2A: f = {A::Mul, O::Ft, true}; return true;
    case 0x2C: f = {A::Sub, O::Ft, true}; return true;
    case 0x2D: f = {A::Msub, O::Ft, true}; return true;
    default: return false;
    }
}

std::uint32_t macLane(const ps2f::Result& r, unsigned lane, std::uint32_t& mac) noexcept
{
    const unsigned shift = 3u - lane;
    if (ps2f::isNegative(r.bits)) mac |= 0x0010u << shift;
    if (r.overflow) mac |= 0x1000u << shift;
    else if (r.underflow) mac |= (0x0100u | 0x0001u) << shift;
    else if (ps2f::isZero(r.bits)) mac |= 0x0001u << shift;
    return r.bits;
}

std::uint32_t zsuo(std::uint32_t mac) noexcept
{
    std::uint32_t s = 0;
    if (mac & 0x000Fu) s |= 1u;
    if (mac & 0x00F0u) s |= 2u;
    if (mac & 0x0F00u) s |= 4u;
    if (mac & 0xF000u) s |= 8u;
    return s;
}

std::int32_t imm11(std::uint32_t w) noexcept { return static_cast<std::int32_t>(w << 21) >> 21; }

std::uint32_t floatBits(double v) noexcept { return ps2f::fromDouble(v).bits; }

} // namespace

VuMicro::VuMicro(std::size_t bytes) : micro_(bytes, 0), data_(bytes, 0)
{
    r_.vf[0].f = {0, 0, 0, 0x3F800000u};
}

void VuMicro::note(std::string what)
{
    if (!unsupported_) unsupported_ = "VU micro: " + std::move(what);
}

std::uint8_t* VuMicro::quad(std::uint32_t index) noexcept
{
    return data_.data() + ((index * 16u) & static_cast<std::uint32_t>(data_.size() - 16u));
}

void VuMicro::settle()
{
    if (q_.active && q_.ready <= cycle_) {
        r_.q = q_.value;
        r_.status = (r_.status & ~(kStatI | kStatD)) | q_.statusDi | (q_.statusDi << 6);
        q_.active = false;
    }
    if (p_.active && p_.ready <= cycle_) {
        r_.p = p_.value;
        p_.active = false;
    }
    auto it = flagQueue_.begin();
    for (; it != flagQueue_.end() && it->ready <= cycle_; ++it) {
        if (it->setsMac) {
            r_.mac = it->mac;
            r_.status = (r_.status & ~0xFu) | it->zsuo | (it->zsuo << 6) | (r_.status & 0xFC0u);
        }
        if (it->setsClip) r_.clip = it->clip;
    }
    flagQueue_.erase(flagQueue_.begin(), it);
}

void VuMicro::waitQ()
{
    if (q_.active) cycle_ = std::max(cycle_, q_.ready);
    settle();
}

void VuMicro::waitP()
{
    if (p_.active) cycle_ = std::max(cycle_, p_.ready);
    settle();
}

void VuMicro::stallFor(unsigned vf, unsigned dest)
{
    if (vf == 0 || dest == 0) return;
    if (vfReady_[vf] > cycle_) {
        cycle_ = vfReady_[vf];
        settle();
    }
}

void VuMicro::run(std::uint32_t pc, std::uint64_t maxPairs)
{
    ++programs_;
    pc_ = pc & static_cast<std::uint32_t>(micro_.size() - 8u);
    branchTarget_.reset();
    ending_ = false;
    running_ = true;
    for (std::uint64_t n = 0; running_; ++n) {
        if (n >= maxPairs) {
            note("program at " + hex(pc) + " ran " + std::to_string(maxPairs) + " pairs without ending");
            running_ = false;
            break;
        }
        step();
    }
    tpc_ = pc_;
    // Results still in flight complete when the program ends (they are visible to the next one).
    cycle_ = std::max({cycle_, q_.active ? q_.ready : 0, p_.active ? p_.ready : 0, cycle_ + kFmacLatency});
    settle();
}

void VuMicro::step()
{
    std::uint32_t lo = 0, hi = 0;
    std::memcpy(&lo, micro_.data() + pc_, 4);
    std::memcpy(&hi, micro_.data() + pc_ + 4, 4);
    const std::uint32_t here = pc_;
    const std::optional<std::uint32_t> jump = branchTarget_;
    branchTarget_.reset();
    const bool wasEnding = ending_;
    ++pairs_;
    settle();

    Write up;
    std::optional<FlagUpdate> flags;
    upper(hi, up, flags);

    Write low;
    if (hi & 0x80000000u) r_.i = lo; // I bit: the lower word is an immediate for I
    else lower(lo, here, low);

    const std::uint64_t ready = cycle_ + kFmacLatency;
    auto commit = [&](const Write& w) {
        if (w.acc) {
            for (unsigned l = 0; l < 4; ++l)
                if (laneOn(w.dest, l)) r_.acc.f[l] = w.value.f[l];
            accReady_ = ready;
        } else if (w.vf && w.reg != 0) {
            for (unsigned l = 0; l < 4; ++l)
                if (laneOn(w.dest, l)) r_.vf[w.reg].f[l] = w.value.f[l];
            vfReady_[w.reg] = ready;
        }
    };
    commit(low);
    commit(up); // the upper write wins when both write the same register
    if (flags) {
        flags->ready = ready;
        flagQueue_.push_back(*flags);
    }

    ++cycle_;
    if (hi & 0x40000000u) ending_ = true; // E: the next pair is the last
    pc_ = jump ? *jump : (here + 8u) & static_cast<std::uint32_t>(micro_.size() - 8u);
    if (wasEnding) running_ = false;
    if (hi & 0x18000000u) note("D/T bit met (debug interrupts are not modelled), at " + hex(here));
}

void VuMicro::upper(std::uint32_t w, Write& out, std::optional<FlagUpdate>& flags)
{
    const unsigned dest = (w >> 21) & 0xFu, ft = (w >> 16) & 31u, fs = (w >> 11) & 31u, fd = (w >> 6) & 31u;
    const unsigned bc = w & 3u;
    const unsigned op = w & 0x3Fu;
    Form form{};
    bool isForm = false;
    if (op < 0x3C) {
        isForm = upperForm(op, form);
        if (!isForm && op != 0x2E) {
            note("upper opcode " + hex(w));
            return;
        }
    } else {
        const unsigned sop = (((w >> 6) & 31u) << 2) | (w & 3u);
        isForm = upperAccForm(sop, form);
        if (!isForm) {
            const VuVector& a = r_.vf[fs];
            switch (sop) {
            case 0x10: case 0x11: case 0x12: case 0x13:
            case 0x14: case 0x15: case 0x16: case 0x17:
            case 0x1D: { // ITOFn, FTOIn, ABS: ft = f(fs)
                stallFor(fs, dest);
                out.vf = true;
                out.reg = ft;
                out.dest = dest;
                static constexpr unsigned kBits[4] = {0, 4, 12, 15};
                for (unsigned l = 0; l < 4; ++l) {
                    const std::uint32_t x = a.f[l];
                    if (sop == 0x1D) out.value.f[l] = x & ~ps2f::kSignBit;
                    else if (sop < 0x14) out.value.f[l] = ps2f::fromFixed(x, kBits[sop & 3u]);
                    else out.value.f[l] = ps2f::toFixed(x, kBits[sop & 3u]);
                }
                return;
            }
            case 0x1F: { // CLIP fs.xyz against |ft.w|
                stallFor(fs, 0xE);
                stallFor(ft, 1);
                const std::uint32_t wBits = r_.vf[ft].f[3];
                const auto lim = static_cast<std::int32_t>((wBits & 0x7F800000u) != 0 ? (wBits & 0x7FFFFFFFu) : 0x007FFFFFu);
                // The clip flag shifts at the time the result is written: compose from the newest
                // value it will have (queued updates included).
                std::uint32_t prev = r_.clip;
                for (const auto& u : flagQueue_)
                    if (u.setsClip) prev = u.clip;
                std::uint32_t clip = (prev << 6) & 0xFFFFFFu;
                for (unsigned l = 0; l < 3; ++l) {
                    const std::uint32_t mag = a.f[l] & 0x7FFFFFFFu;
                    const auto m = static_cast<std::int32_t>((a.f[l] & 0x7F800000u) != 0 ? mag : 0u);
                    const bool neg = (a.f[l] & ps2f::kSignBit) != 0;
                    if (!neg && m > lim) clip |= 1u << (l * 2);
                    if (neg && m > lim) clip |= 2u << (l * 2);
                }
                FlagUpdate u{};
                u.setsClip = true;
                u.clip = clip;
                flags = u;
                return;
            }
            case 0x2E: // OPMULA
                break;
            case 0x2F: return; // NOP
            default: note("upper special opcode " + hex(w)); return;
            }
        }
    }

    if (!isForm) { // OPMULA (special 0x2E) / OPMSUB (0x2E)
        const bool toAcc = op >= 0x3C;
        stallFor(fs, 0xE);
        stallFor(ft, 0xE);
        const VuVector a = r_.vf[fs], b = r_.vf[ft], acc = r_.acc;
        out.acc = toAcc;
        out.vf = !toAcc;
        out.reg = fd;
        out.dest = 0xE;
        std::uint32_t mac = 0;
        for (unsigned l = 0; l < 3; ++l) {
            const unsigned l1 = (l + 1u) % 3u, l2 = (l + 2u) % 3u;
            const ps2f::Result res = toAcc ? ps2f::mul(a.f[l1], b.f[l2]) : ps2f::msub(acc.f[l], a.f[l1], b.f[l2]);
            out.value.f[l] = macLane(res, l, mac);
        }
        FlagUpdate u{};
        u.setsMac = true;
        u.mac = mac;
        u.zsuo = zsuo(mac);
        flags = u;
        return;
    }

    stallFor(fs, dest);
    if (form.operand == Operand::Ft) stallFor(ft, dest);
    if (form.operand == Operand::Bc) stallFor(ft, 8u >> bc);
    const VuVector a = r_.vf[fs], b = r_.vf[ft], acc = r_.acc;
    out.acc = form.toAcc;
    out.vf = !form.toAcc;
    out.reg = fd;
    out.dest = dest;
    std::uint32_t mac = 0;
    const bool setsFlags = form.arith != Arith::Max && form.arith != Arith::Min;
    for (unsigned l = 0; l < 4; ++l) {
        if (!laneOn(dest, l)) continue;
        std::uint32_t y = 0;
        switch (form.operand) {
        case Operand::Ft: y = b.f[l]; break;
        case Operand::Bc: y = b.f[bc]; break;
        case Operand::Q: y = r_.q; break;
        case Operand::I: y = r_.i; break;
        }
        const std::uint32_t x = a.f[l];
        switch (form.arith) {
        case Arith::Add: out.value.f[l] = macLane(ps2f::add(x, y), l, mac); break;
        case Arith::Sub: out.value.f[l] = macLane(ps2f::sub(x, y), l, mac); break;
        case Arith::Mul: out.value.f[l] = macLane(ps2f::mul(x, y), l, mac); break;
        case Arith::Madd: out.value.f[l] = macLane(ps2f::madd(acc.f[l], x, y), l, mac); break;
        case Arith::Msub: out.value.f[l] = macLane(ps2f::msub(acc.f[l], x, y), l, mac); break;
        case Arith::Max: out.value.f[l] = ps2f::maxBits(x, y); break;
        case Arith::Min: out.value.f[l] = ps2f::minBits(x, y); break;
        }
    }
    if (setsFlags) {
        FlagUpdate u{};
        u.setsMac = true;
        u.mac = mac;
        u.zsuo = zsuo(mac);
        flags = u;
    }
}

bool VuMicro::lower(std::uint32_t w, std::uint32_t pc, Write& out)
{
    const unsigned dest = (w >> 21) & 0xFu, it = (w >> 16) & 31u, is = (w >> 11) & 31u, id = (w >> 6) & 31u;
    const unsigned fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
    const unsigned it4 = it & 15u, is4 = is & 15u, id4 = id & 15u;
    auto vi = [&](unsigned n) -> std::uint32_t { return r_.vi[n & 15u]; };
    auto branchTo = [&](bool taken) {
        if (taken) branchTarget_ = (pc + 8u + static_cast<std::uint32_t>(imm11(w) * 8)) & static_cast<std::uint32_t>(micro_.size() - 8u);
    };
    auto load = [&](unsigned reg, std::uint32_t index) {
        out.vf = true;
        out.reg = reg;
        out.dest = dest;
        std::memcpy(out.value.f.data(), quad(index), 16);
    };
    auto store = [&](unsigned reg, std::uint32_t index) {
        stallFor(reg, dest);
        std::uint8_t* q = quad(index);
        for (unsigned l = 0; l < 4; ++l)
            if (laneOn(dest, l)) std::memcpy(q + l * 4u, &r_.vf[reg].f[l], 4);
    };
    auto efu = [&](double v, unsigned latency) {
        if (p_.active) waitP();
        p_ = {true, cycle_ + latency, floatBits(v), 0};
    };
    auto fv = [&](unsigned reg, unsigned lane) { return ps2f::toDouble(r_.vf[reg].f[lane]); };

    const unsigned op = w >> 25;
    switch (op) {
    case 0x00: load(it, vi(is) + static_cast<std::uint32_t>(imm11(w))); return true;  // LQ
    case 0x01: store(is, vi(it) + static_cast<std::uint32_t>(imm11(w))); return true; // SQ
    case 0x04: { // ILW: one lane's low 16 bits
        const std::uint8_t* q = quad(vi(is) + static_cast<std::uint32_t>(imm11(w)));
        for (unsigned l = 0; l < 4; ++l)
            if (laneOn(dest, l)) {
                std::uint16_t h = 0;
                std::memcpy(&h, q + l * 4u, 2);
                setVi(it4, h);
            }
        return true;
    }
    case 0x05: { // ISW
        std::uint8_t* q = quad(vi(is) + static_cast<std::uint32_t>(imm11(w)));
        const std::uint32_t v = vi(it);
        for (unsigned l = 0; l < 4; ++l)
            if (laneOn(dest, l)) std::memcpy(q + l * 4u, &v, 4);
        return true;
    }
    case 0x08: setVi(it4, vi(is) + (((w >> 10) & 0x7800u) | (w & 0x7FFu))); return true; // IADDIU
    case 0x09: setVi(it4, vi(is) - (((w >> 10) & 0x7800u) | (w & 0x7FFu))); return true; // ISUBIU
    case 0x10: settle(); setVi(1, (r_.clip & 0xFFFFFFu) == (w & 0xFFFFFFu) ? 1u : 0u); return true; // FCEQ
    case 0x11: // FCSET
        for (auto& u : flagQueue_) u.setsClip = false;
        r_.clip = w & 0xFFFFFFu;
        return true;
    case 0x12: settle(); setVi(1, (r_.clip & w & 0xFFFFFFu) != 0 ? 1u : 0u); return true;                      // FCAND
    case 0x13: settle(); setVi(1, ((r_.clip | w) & 0xFFFFFFu) == 0xFFFFFFu ? 1u : 0u); return true;             // FCOR
    case 0x14: settle(); setVi(it4, (r_.status & 0xFFFu) == (((w >> 10) & 0x800u) | (w & 0x7FFu)) ? 1u : 0u); return true; // FSEQ
    case 0x15: r_.status = (r_.status & 0x3Fu) | ((((w >> 10) & 0x800u) | (w & 0x7FFu)) & 0xFC0u); return true; // FSSET
    case 0x16: settle(); setVi(it4, r_.status & (((w >> 10) & 0x800u) | (w & 0x7FFu))); return true;           // FSAND
    case 0x17: settle(); setVi(it4, (r_.status | (((w >> 10) & 0x800u) | (w & 0x7FFu))) & 0xFFFu); return true; // FSOR
    case 0x18: settle(); setVi(it4, (r_.mac & 0xFFFFu) == vi(is) ? 1u : 0u); return true; // FMEQ
    case 0x1A: settle(); setVi(it4, r_.mac & vi(is)); return true;                        // FMAND
    case 0x1B: settle(); setVi(it4, (r_.mac | vi(is)) & 0xFFFFu); return true;            // FMOR
    case 0x1C: settle(); setVi(it4, r_.clip & 0xFFFu); return true;                       // FCGET
    case 0x20: branchTo(true); return true;                                               // B
    case 0x21: setVi(it4, (pc + 16u) / 8u); branchTo(true); return true;                  // BAL
    case 0x24: branchTarget_ = (vi(is) * 8u) & static_cast<std::uint32_t>(micro_.size() - 8u); return true; // JR
    case 0x25: { // JALR
        const std::uint32_t target = (vi(is) * 8u) & static_cast<std::uint32_t>(micro_.size() - 8u);
        setVi(it4, (pc + 16u) / 8u);
        branchTarget_ = target;
        return true;
    }
    case 0x28: branchTo(vi(it) == vi(is)); return true;                                     // IBEQ
    case 0x29: branchTo(vi(it) != vi(is)); return true;                                     // IBNE
    case 0x2C: branchTo(static_cast<std::int16_t>(vi(is)) < 0); return true;               // IBLTZ
    case 0x2D: branchTo(static_cast<std::int16_t>(vi(is)) > 0); return true;               // IBGTZ
    case 0x2E: branchTo(static_cast<std::int16_t>(vi(is)) <= 0); return true;              // IBLEZ
    case 0x2F: branchTo(static_cast<std::int16_t>(vi(is)) >= 0); return true;              // IBGEZ
    case 0x40: break;
    default: note("lower opcode " + hex(w) + " at " + hex(pc)); return false;
    }

    const unsigned fn = w & 0x3Fu;
    switch (fn) {
    case 0x30: setVi(id4, vi(is) + vi(it)); return true; // IADD
    case 0x31: setVi(id4, vi(is) - vi(it)); return true; // ISUB
    case 0x32: { // IADDI: imm5 in bits 10:6
        const std::uint32_t imm5 = (w >> 6) & 31u;
        setVi(it4, vi(is) + ((imm5 & 0x10u) ? (imm5 | 0xFFFFFFE0u) : imm5));
        return true;
    }
    case 0x34: setVi(id4, vi(is) & vi(it)); return true; // IAND
    case 0x35: setVi(id4, vi(is) | vi(it)); return true; // IOR
    case 0x3C: case 0x3D: case 0x3E: case 0x3F: break;
    default: note("lower special opcode " + hex(w) + " at " + hex(pc)); return false;
    }

    const unsigned sop = (((w >> 6) & 31u) << 2) | (w & 3u);
    switch (sop) {
    case 0x30: case 0x31: { // MOVE, MR32: ft = fs
        stallFor(is, 0xF);
        out.vf = true;
        out.reg = it;
        out.dest = dest;
        for (unsigned l = 0; l < 4; ++l) out.value.f[l] = r_.vf[is].f[sop == 0x30 ? l : (l + 1u) & 3u];
        return true;
    }
    case 0x34: load(it, vi(is)); setVi(is4, vi(is) + 1u); return true;           // LQI
    case 0x35: store(is, vi(it)); setVi(it4, vi(it) + 1u); return true;          // SQI
    case 0x36: setVi(is4, vi(is) - 1u); load(it, vi(is)); return true;           // LQD
    case 0x37: setVi(it4, vi(it) - 1u); store(is, vi(it)); return true;          // SQD
    case 0x38: case 0x39: case 0x3A: { // DIV, SQRT, RSQRT
        if (q_.active) waitQ();
        stallFor(is, 8u >> fsf);
        stallFor(it, 8u >> ftf);
        const std::uint32_t x = r_.vf[is].f[fsf], y = r_.vf[it].f[ftf];
        std::uint32_t di = 0, qv = 0;
        if (sop == 0x39) {
            if (ps2f::isNegative(y) && !ps2f::isZero(y)) di |= kStatI;
            qv = ps2f::isZero(y) ? 0u : ps2f::sqrtAbs(y).bits;
        } else if (ps2f::isZero(y)) {
            di |= ps2f::isZero(x) ? kStatI : kStatD;
            const std::uint32_t sign = sop == 0x38 ? ((x ^ y) & ps2f::kSignBit) : (x & ps2f::kSignBit);
            qv = sign | ps2f::kMaxMagnitude;
        } else if (sop == 0x38) {
            qv = ps2f::div(x, y).bits;
        } else {
            if (ps2f::isNegative(y)) di |= kStatI;
            qv = ps2f::rsqrtAbs(x, y).bits;
        }
        q_ = {true, cycle_ + (sop == 0x3A ? 13u : 7u), qv, di};
        return true;
    }
    case 0x3B: waitQ(); return true; // WAITQ
    case 0x3C: stallFor(is, 8u >> fsf); setVi(it4, r_.vf[is].f[fsf] & 0xFFFFu); return true; // MTIR
    case 0x3D: { // MFIR
        out.vf = true;
        out.reg = it;
        out.dest = dest;
        const auto v = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(vi(is))));
        out.value.f = {v, v, v, v};
        return true;
    }
    case 0x3E: { // ILWR
        const std::uint8_t* q = quad(vi(is));
        for (unsigned l = 0; l < 4; ++l)
            if (laneOn(dest, l)) {
                std::uint16_t h = 0;
                std::memcpy(&h, q + l * 4u, 2);
                setVi(it4, h);
            }
        return true;
    }
    case 0x3F: { // ISWR
        std::uint8_t* q = quad(vi(is));
        const std::uint32_t v = vi(it);
        for (unsigned l = 0; l < 4; ++l)
            if (laneOn(dest, l)) std::memcpy(q + l * 4u, &v, 4);
        return true;
    }
    case 0x40: case 0x41: { // RNEXT, RGET
        if (sop == 0x40) {
            // 23-bit LFSR step as PCSX2 models it (taps at bits 4 and 22): Hypothesis.
            std::uint32_t r = r_.r;
            const std::uint32_t feedback = ((r >> 4) ^ (r >> 22)) & 1u;
            r = (r << 1) ^ feedback;
            r_.r = (r & 0x7FFFFFu) | 0x3F800000u;
        }
        out.vf = true;
        out.reg = it;
        out.dest = dest;
        out.value.f = {r_.r, r_.r, r_.r, r_.r};
        return true;
    }
    case 0x42: r_.r = 0x3F800000u | (r_.vf[is].f[fsf] & 0x7FFFFFu); return true;               // RINIT
    case 0x43: r_.r = 0x3F800000u | ((r_.r ^ r_.vf[is].f[fsf]) & 0x7FFFFFu); return true;      // RXOR
    case 0x64: { // MFP
        out.vf = true;
        out.reg = it;
        out.dest = dest;
        out.value.f = {r_.p, r_.p, r_.p, r_.p};
        return true;
    }
    case 0x68: setVi(it4, top_ ? top_() : 0u); return true;   // XTOP
    case 0x69: setVi(it4, itop_ ? itop_() : 0u); return true; // XITOP
    case 0x6C: // XGKICK
        if (!xgkick_) {
            note("XGKICK with no GIF attached");
            return false;
        }
        xgkick_((vi(is) * 16u) & static_cast<std::uint32_t>(data_.size() - 16u));
        return true;
    // EFU (P register). Results from host doubles, rounded once: may differ from hardware in the
    // last bits (Hypothesis); latencies are PCSX2's.
    case 0x70: stallFor(is, 0xE); efu(fv(is, 0) * fv(is, 0) + fv(is, 1) * fv(is, 1) + fv(is, 2) * fv(is, 2), 11); return true; // ESADD
    case 0x71: { stallFor(is, 0xE); const double s = fv(is, 0) * fv(is, 0) + fv(is, 1) * fv(is, 1) + fv(is, 2) * fv(is, 2); efu(s == 0 ? 0 : 1.0 / s, 18); return true; } // ERSADD
    case 0x72: stallFor(is, 0xE); efu(std::sqrt(fv(is, 0) * fv(is, 0) + fv(is, 1) * fv(is, 1) + fv(is, 2) * fv(is, 2)), 18); return true; // ELENG
    case 0x73: { stallFor(is, 0xE); const double s = std::sqrt(fv(is, 0) * fv(is, 0) + fv(is, 1) * fv(is, 1) + fv(is, 2) * fv(is, 2)); efu(s == 0 ? 0 : 1.0 / s, 24); return true; } // ERLENG
    case 0x74: stallFor(is, 0xC); efu(fv(is, 0) == 0 ? 0 : std::atan(fv(is, 1) / fv(is, 0)), 54); return true; // EATANxy
    case 0x75: stallFor(is, 0xA); efu(fv(is, 0) == 0 ? 0 : std::atan(fv(is, 2) / fv(is, 0)), 54); return true; // EATANxz
    case 0x76: stallFor(is, 0xF); efu(fv(is, 0) + fv(is, 1) + fv(is, 2) + fv(is, 3), 12); return true;      // ESUM
    case 0x78: stallFor(is, 8u >> fsf); efu(std::sqrt(std::fabs(fv(is, fsf))), 12); return true;          // ESQRT
    case 0x79: { stallFor(is, 8u >> fsf); const double s = std::sqrt(std::fabs(fv(is, fsf))); efu(s == 0 ? 0 : 1.0 / s, 18); return true; } // ERSQRT
    case 0x7A: { stallFor(is, 8u >> fsf); const double x = fv(is, fsf); efu(x == 0 ? 0 : 1.0 / x, 12); return true; } // ERCPR
    case 0x7B: waitP(); return true;                                                                          // WAITP
    case 0x7C: stallFor(is, 8u >> fsf); efu(std::sin(fv(is, fsf)), 29); return true;                         // ESIN
    case 0x7D: stallFor(is, 8u >> fsf); efu(std::atan(fv(is, fsf)), 54); return true;                        // EATAN
    case 0x7E: stallFor(is, 8u >> fsf); efu(std::exp(-fv(is, fsf)), 44); return true;                        // EEXP
    default: note("lower special2 opcode " + hex(w) + " at " + hex(pc)); return false;
    }
}

} // namespace p3fes::vu
