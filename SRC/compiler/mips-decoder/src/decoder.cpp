// R5900 decode tables. Every table entry is checked by tests/compiler/test_r5900_decoder.cpp.
#include "p3fes/mips/r5900.hpp"

#include <array>

namespace p3fes::mips {
namespace {

constexpr OpInfo kInfo[] = {
#define P3FES_X(id, mnem, layout, flags) {mnem, Layout::layout, static_cast<std::uint32_t>(flags)},
    P3FES_R5900_OPS(P3FES_X)
#undef P3FES_X
};
static_assert(std::size(kInfo) == static_cast<std::size_t>(Op::Count));

// Field masks.
constexpr std::uint32_t kRs = 0x03E00000u;
constexpr std::uint32_t kRt = 0x001F0000u;
constexpr std::uint32_t kRd = 0x0000F800u;
constexpr std::uint32_t kSa = 0x000007C0u;

using enum Op;
constexpr Op X_ = Invalid;

constexpr std::array<Op, 64> kPrimary = {
    X_, X_, J, Jal, Beq, Bne, Blez, Bgtz,                 // 0x00 SPECIAL, 0x01 REGIMM
    Addi, Addiu, Slti, Sltiu, Andi, Ori, Xori, Lui,
    X_, X_, X_, X_, Beql, Bnel, Blezl, Bgtzl,             // 0x10-0x12 COP0-2, 0x13 COP3 (not on the EE)
    Daddi, Daddiu, Ldl, Ldr, X_, X_, Lq, Sq,              // 0x1C MMI, 0x1D undefined
    Lb, Lh, Lwl, Lw, Lbu, Lhu, Lwr, Lwu,
    Sb, Sh, Swl, Sw, Sdl, Sdr, Swr, Cache,
    X_, Lwc1, X_, Pref, X_, X_, Lqc2, Ld,                 // no LL, LWC2, LLD, LDC1
    X_, Swc1, X_, X_, X_, X_, Sqc2, Sd,                   // no SC, SWC2, SCD, SDC1
};

constexpr std::array<Op, 64> kSpecial = {
    Sll, X_, Srl, Sra, Sllv, X_, Srlv, Srav,
    Jr, Jalr, Movz, Movn, Syscall, Break, X_, Sync,
    Mfhi, Mthi, Mflo, Mtlo, Dsllv, X_, Dsrlv, Dsrav,
    Mult, Multu, Div, Divu, X_, X_, X_, X_,               // no DMULT/DDIV on the EE
    Add, Addu, Sub, Subu, And, Or, Xor, Nor,
    Mfsa, Mtsa, Slt, Sltu, Dadd, Daddu, Dsub, Dsubu,
    Tge, Tgeu, Tlt, Tltu, Teq, X_, Tne, X_,
    Dsll, X_, Dsrl, Dsra, Dsll32, X_, Dsrl32, Dsra32,
};

constexpr std::array<Op, 32> kRegimm = {
    Bltz, Bgez, Bltzl, Bgezl, X_, X_, X_, X_,
    Tgei, Tgeiu, Tlti, Tltiu, Teqi, X_, Tnei, X_,
    Bltzal, Bgezal, Bltzall, Bgezall, X_, X_, X_, X_,
    Mtsab, Mtsah, X_, X_, X_, X_, X_, X_,
};

constexpr std::array<Op, 64> kMmi = {
    Madd, Maddu, X_, X_, Plzcw, X_, X_, X_,
    X_, X_, X_, X_, X_, X_, X_, X_,                       // 0x08 MMI0, 0x09 MMI2
    Mfhi1, Mthi1, Mflo1, Mtlo1, X_, X_, X_, X_,
    Mult1, Multu1, Div1, Divu1, X_, X_, X_, X_,
    Madd1, Maddu1, X_, X_, X_, X_, X_, X_,
    X_, X_, X_, X_, X_, X_, X_, X_,                       // 0x28 MMI1, 0x29 MMI3
    X_, X_, X_, X_, Psllh, X_, Psrlh, Psrah,              // 0x30 PMFHL, 0x31 PMTHL
    X_, X_, X_, X_, Psllw, X_, Psrlw, Psraw,
};

constexpr std::array<Op, 32> kMmi0 = {
    Paddw, Psubw, Pcgtw, Pmaxw, Paddh, Psubh, Pcgth, Pmaxh,
    Paddb, Psubb, Pcgtb, X_, X_, X_, X_, X_,
    Paddsw, Psubsw, Pextlw, Ppacw, Paddsh, Psubsh, Pextlh, Ppach,
    Paddsb, Psubsb, Pextlb, Ppacb, X_, X_, Pext5, Ppac5,
};

constexpr std::array<Op, 32> kMmi1 = {
    X_, Pabsw, Pceqw, Pminw, Padsbh, Pabsh, Pceqh, Pminh,
    X_, X_, Pceqb, X_, X_, X_, X_, X_,
    Padduw, Psubuw, Pextuw, X_, Padduh, Psubuh, Pextuh, X_,
    Paddub, Psubub, Pextub, Qfsrv, X_, X_, X_, X_,
};

constexpr std::array<Op, 32> kMmi2 = {
    Pmaddw, X_, Psllvw, Psrlvw, Pmsubw, X_, X_, X_,
    Pmfhi, Pmflo, Pinth, X_, Pmultw, Pdivw, Pcpyld, X_,
    Pmaddh, Phmadh, Pand, Pxor, Pmsubh, Phmsbh, X_, X_,
    X_, X_, Pexeh, Prevh, Pmulth, Pdivbw, Pexew, Prot3w,
};

constexpr std::array<Op, 32> kMmi3 = {
    Pmadduw, X_, X_, Psravw, X_, X_, X_, X_,
    Pmthi, Pmtlo, Pinteh, X_, Pmultuw, Pdivuw, Pcpyud, X_,
    X_, X_, Por, Pnor, X_, X_, X_, X_,
    X_, X_, Pexch, Pcpyh, X_, X_, Pexcw, X_,
};

constexpr std::array<Op, 64> kCop1S = {
    AddS, SubS, MulS, DivS, SqrtS, AbsS, MovS, NegS,
    X_, X_, X_, X_, X_, X_, X_, X_,
    X_, X_, X_, X_, X_, X_, RsqrtS, X_,
    AddaS, SubaS, MulaS, X_, MaddS, MsubS, MaddaS, MsubaS,
    X_, X_, X_, X_, CvtWS, X_, X_, X_,
    MaxS, MinS, X_, X_, X_, X_, X_, X_,
    CFS, X_, CEqS, X_, CLtS, X_, CLeS, X_,
    X_, X_, X_, X_, X_, X_, X_, X_,
};

// COP2 special1: funct 0x00..0x3B (0x3C..0x3F select special2).
constexpr std::array<Op, 64> kVuSpecial1 = {
    VaddBc, VaddBc, VaddBc, VaddBc, VsubBc, VsubBc, VsubBc, VsubBc,
    VmaddBc, VmaddBc, VmaddBc, VmaddBc, VmsubBc, VmsubBc, VmsubBc, VmsubBc,
    VmaxBc, VmaxBc, VmaxBc, VmaxBc, VminiBc, VminiBc, VminiBc, VminiBc,
    VmulBc, VmulBc, VmulBc, VmulBc, VmulQ, VmaxI, VmulI, VminiI,
    VaddQ, VmaddQ, VaddI, VmaddI, VsubQ, VmsubQ, VsubI, VmsubI,
    Vadd, Vmadd, Vmul, Vmax, Vsub, Vmsub, Vopmsub, Vmini,
    Viadd, Visub, Viaddi, X_, Viand, Vior, X_, X_,
    Vcallms, Vcallmsr, X_, X_, X_, X_, X_, X_,
};

// COP2 special2: index = sa * 4 + (funct & 3); entries past 0x43 are undefined.
constexpr std::array<Op, 68> kVuSpecial2 = {
    VaddaBc, VaddaBc, VaddaBc, VaddaBc, VsubaBc, VsubaBc, VsubaBc, VsubaBc,
    VmaddaBc, VmaddaBc, VmaddaBc, VmaddaBc, VmsubaBc, VmsubaBc, VmsubaBc, VmsubaBc,
    Vitof0, Vitof4, Vitof12, Vitof15, Vftoi0, Vftoi4, Vftoi12, Vftoi15,
    VmulaBc, VmulaBc, VmulaBc, VmulaBc, VmulaQ, Vabs, VmulaI, Vclipw,
    VaddaQ, VmaddaQ, VaddaI, VmaddaI, VsubaQ, VmsubaQ, VsubaI, VmsubaI,
    Vadda, Vmadda, Vmula, X_, Vsuba, Vmsuba, Vopmula, Vnop,
    Vmove, Vmr32, X_, X_, Vlqi, Vsqi, Vlqd, Vsqd,
    Vdiv, Vsqrt, Vrsqrt, Vwaitq, Vmtir, Vmfir, Vilwr, Viswr,
    Vrnext, Vrget, Vrinit, Vrxor,
};

Op decodeOp(std::uint32_t w) noexcept
{
    const std::uint32_t opcode = w >> 26;
    const std::uint32_t rs = (w >> 21) & 31u;
    const std::uint32_t rt = (w >> 16) & 31u;
    const std::uint32_t sa = (w >> 6) & 31u;
    const std::uint32_t funct = w & 63u;
    switch (opcode) {
    case 0x00: return kSpecial[funct];
    case 0x01: return kRegimm[rt];
    case 0x10: // COP0
        switch (rs) {
        case 0: return Mfc0;
        case 4: return Mtc0;
        case 8: {
            constexpr std::array<Op, 4> bc = {Bc0f, Bc0t, Bc0fl, Bc0tl};
            return rt < 4 ? bc[rt] : Invalid;
        }
        case 16:
            switch (funct) {
            case 1: return Tlbr;
            case 2: return Tlbwi;
            case 6: return Tlbwr;
            case 8: return Tlbp;
            case 24: return Eret;
            case 56: return Ei;
            case 57: return Di;
            default: return Invalid;
            }
        default: return Invalid;
        }
    case 0x11: // COP1
        switch (rs) {
        case 0: return Mfc1;
        case 2: return Cfc1;
        case 4: return Mtc1;
        case 6: return Ctc1;
        case 8: {
            constexpr std::array<Op, 4> bc = {Bc1f, Bc1t, Bc1fl, Bc1tl};
            return rt < 4 ? bc[rt] : Invalid;
        }
        case 16: return kCop1S[funct];
        case 20: return funct == 32 ? CvtSW : Invalid;
        default: return Invalid;
        }
    case 0x12: // COP2
        if ((rs & 16u) != 0) {
            if (funct < 0x3C) return kVuSpecial1[funct];
            const std::uint32_t index = sa * 4u + (funct & 3u);
            return index < kVuSpecial2.size() ? kVuSpecial2[index] : Invalid;
        }
        switch (rs) {
        case 1: return Qmfc2;
        case 2: return Cfc2;
        case 5: return Qmtc2;
        case 6: return Ctc2;
        case 8: {
            constexpr std::array<Op, 4> bc = {Bc2f, Bc2t, Bc2fl, Bc2tl};
            return rt < 4 ? bc[rt] : Invalid;
        }
        default: return Invalid;
        }
    case 0x1C: // MMI
        switch (funct) {
        case 0x08: return kMmi0[sa];
        case 0x28: return kMmi1[sa];
        case 0x09: return kMmi2[sa];
        case 0x29: return kMmi3[sa];
        case 0x30: return sa <= 4 ? Pmfhl : Invalid;  // .lw .uw .slw .lh .sh
        case 0x31: return sa == 0 ? Pmthl : Invalid;  // .lw only
        default: return kMmi[funct];
        }
    default: return kPrimary[opcode];
    }
}

// Bits the canonical encoding of `op` leaves at zero (fields the instruction does not use).
std::uint32_t zeroMask(Op op) noexcept
{
    switch (op) {
    case Sll: case Srl: case Sra: case Dsll: case Dsrl: case Dsra: case Dsll32: case Dsrl32: case Dsra32:
    case Psllh: case Psrlh: case Psrah: case Psllw: case Psrlw: case Psraw:
        return kRs;
    case Sllv: case Srlv: case Srav: case Dsllv: case Dsrlv: case Dsrav:
    case Movz: case Movn: case Mult: case Multu:
    case Add: case Addu: case Sub: case Subu: case And: case Or: case Xor: case Nor:
    case Slt: case Sltu: case Dadd: case Daddu: case Dsub: case Dsubu:
    case Madd: case Maddu: case Mult1: case Multu1: case Madd1: case Maddu1:
        return kSa;
    case Jr: return kRt | kRd | kSa;
    case Jalr: return kRt | kSa;
    case Sync: return kRs | kRt | kRd;
    case Mfhi: case Mflo: case Mfsa: case Mfhi1: case Mflo1: return kRs | kRt | kSa;
    case Mthi: case Mtlo: case Mtsa: case Mthi1: case Mtlo1: return kRt | kRd | kSa;
    case Div: case Divu: case Div1: case Divu1: return kRd | kSa;
    case Plzcw: return kRt | kSa;
    case Lui: return kRs;
    // MMI sub-tables use sa as the opcode; only unused register fields are checked.
    case Pext5: case Ppac5: case Pabsw: case Pabsh: case Pexeh: case Prevh: case Pexew: case Prot3w:
    case Pexch: case Pcpyh: case Pexcw:
        return kRs;
    case Pmfhi: case Pmflo: case Pmfhl: return kRs | kRt;
    case Pmthi: case Pmtlo: case Pmthl: return kRt | kRd;
    case Pdivw: case Pdivuw: case Pdivbw: return kRd;
    case Tlbr: case Tlbwi: case Tlbwr: case Tlbp: case Eret: case Ei: case Di: return 0x01FFFFC0u;
    case Mfc1: case Mtc1: case Cfc1: case Ctc1: return 0x000007FFu;
    case AbsS: case MovS: case NegS: case CvtWS: case CvtSW: return kRt;          // ft unused
    case SqrtS: return kRd;                                                         // fs unused
    case AddaS: case SubaS: case MulaS: case MaddaS: case MsubaS:
    case CFS: case CEqS: case CLtS: case CLeS:
        return kSa;                                                                 // fd unused
    case Qmfc2: case Qmtc2: case Cfc2: case Ctc2: return 0x000007FEu;
    default: return 0;
    }
}

} // namespace

const OpInfo& info(Op op) noexcept
{
    const auto index = static_cast<std::size_t>(op);
    return index < std::size(kInfo) ? kInfo[index] : kInfo[0];
}

Instruction decode(std::uint32_t word, std::uint32_t address) noexcept
{
    Instruction insn;
    insn.word = word;
    insn.address = address;
    insn.op = decodeOp(word);
    insn.rs = static_cast<std::uint8_t>((word >> 21) & 31u);
    insn.rt = static_cast<std::uint8_t>((word >> 16) & 31u);
    insn.rd = static_cast<std::uint8_t>((word >> 11) & 31u);
    insn.sa = static_cast<std::uint8_t>((word >> 6) & 31u);
    insn.uimm = word & 0xFFFFu;
    insn.simm = static_cast<std::int32_t>(static_cast<std::int16_t>(word & 0xFFFFu));
    insn.nonCanonical = insn.valid() && (word & zeroMask(insn.op)) != 0;
    if (insn.op == Sync && insn.sa != 0 && insn.sa != 0x10) insn.nonCanonical = true;
    return insn;
}

std::optional<std::uint32_t> directTarget(const Instruction& insn) noexcept
{
    if (insn.has(kBranch)) {
        return insn.address + 4u + (static_cast<std::uint32_t>(insn.simm) << 2);
    }
    if (insn.has(kJump)) {
        return ((insn.address + 4u) & 0xF0000000u) | ((insn.word & 0x03FFFFFFu) << 2);
    }
    return std::nullopt;
}

bool endsBlockUnconditionally(const Instruction& insn) noexcept
{
    switch (insn.op) {
    case J: case Jr: case Eret: return true;
    case Beq: case Beql: return insn.rs == insn.rt;
    case Bgez: case Bgezl: return insn.rs == 0;
    default: return false;
    }
}

} // namespace p3fes::mips
