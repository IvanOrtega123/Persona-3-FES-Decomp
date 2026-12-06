// MIPS R5900 (PlayStation 2 Emotion Engine) instruction decoder.
//
// The decoder is pure: it maps one 32-bit little-endian instruction word (plus its address, for
// PC-relative targets) to an Instruction. It knows nothing about memory, the guest CPU state or
// the game. Encodings follow Sony's "EE Core Instruction Set Manual" and "VU User's Manual"
// (macro mode); see docs/mips-r5900.md for the tables and the cross-checks done.
//
// Encodings the R5900 does not define (COP3, LL/SC, LDC1, the D/L FPU formats, unused function
// codes...) decode to Op::Invalid. Words that decode to a defined instruction but have a non-zero
// value in a field the instruction does not use are still decoded, and flagged `nonCanonical`: the
// hardware ignores those bits, but no assembler produces them, which makes them evidence of data.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace p3fes::mips {

// Operand layouts. They drive the disassembly text and say which fields an instruction reads.
enum class Layout : std::uint8_t {
    None,         // nop-like: tlbr, eret, ei, di, vnop, vwaitq
    RdRsRt,       // add rd, rs, rt
    RdRtRs,       // sllv rd, rt, rs
    RdRtSa,       // sll rd, rt, sa
    RdRs,         // plzcw rd, rs
    RdRt,         // pabsw rd, rt
    Rd,           // mfhi rd
    Rs,           // mthi rs / jr rs
    RsRt,         // div rs, rt / teq rs, rt
    RtRsImmS,     // addiu rt, rs, simm
    RtRsImmU,     // andi rt, rs, uimm
    RtImmU,       // lui rt, uimm
    RsImmS,       // tgei rs, simm / mtsab rs, simm
    Mem,          // lw rt, simm(rs)
    FtMem,        // lwc1 $ft, simm(rs)
    VfMem,        // lqc2 $vf, simm(rs)
    OpMem,        // cache op, simm(rs) / pref hint, simm(rs)
    BranchRsRt,   // beq rs, rt, target
    BranchRs,     // bgez rs, target
    Branch,       // bc1f target
    JumpTarget,   // j target
    JalrRdRs,     // jalr rd, rs
    Code,         // syscall code / break code
    Sync,         // sync.l / sync.p
    Cop0RtRd,     // mfc0 rt, $rd
    FpuRtFs,      // mfc1 rt, $fs
    FpuRtCs,      // cfc1 rt, $fcrN
    FdFsFt,       // add.s $fd, $fs, $ft
    FdFs,         // mov.s $fd, $fs
    FdFt,         // sqrt.s $fd, $ft (the R5900 reads ft, not fs)
    FsFt,         // adda.s $fs, $ft / c.eq.s $fs, $ft
    Cop2RtVf,     // qmfc2 rt, $vf
    Cop2RtVi,     // cfc2 rt, $vi
    PmfhlRd,      // pmfhl.fmt rd
    PmthlRs,      // pmthl.lw rs
    // VU0 macro mode (COP2 with the CO bit set); `dest` is bits 24..21.
    VuFdFsFt,     // vadd.dest $fd, $fs, $ft
    VuFdFsFtBc,   // vaddx.dest $fd, $fs, $ftx
    VuFdFsQ,      // vaddq.dest $fd, $fs, Q
    VuFdFsI,      // vaddi.dest $fd, $fs, I
    VuAccFsFt,    // vadda.dest ACC, $fs, $ft
    VuAccFsFtBc,  // vaddax.dest ACC, $fs, $ftx
    VuAccFsQ,     // vaddaq.dest ACC, $fs, Q
    VuAccFsI,     // vaddai.dest ACC, $fs, I
    VuFtFs,       // vitof0.dest $ft, $fs / vmove / vmr32 / vabs
    VuClip,       // vclipw.xyz $fs, $ftw
    VuDiv,        // vdiv Q, $fs.fsf, $ft.ftf / vrsqrt
    VuSqrt,       // vsqrt Q, $ft.ftf
    VuLoadInc,    // vlqi.dest $ft, ($is++)
    VuStoreInc,   // vsqi.dest $fs, ($it++)
    VuLoadDec,    // vlqd.dest $ft, (--$is)
    VuStoreDec,   // vsqd.dest $fs, (--$it)
    VuMtir,       // vmtir $it, $fs.fsf
    VuMfir,       // vmfir.dest $ft, $is
    VuIlwr,       // vilwr.dest $it, ($is) / viswr
    VuRandFt,     // vrnext.dest $ft, R / vrget
    VuRandFs,     // vrinit R, $fs.fsf / vrxor
    VuIdIsIt,     // viadd $id, $is, $it
    VuItIsImm5,   // viaddi $it, $is, imm5
    VuCallms,     // vcallms imm15 (byte address = imm15 * 8)
    VuCallmsr,    // vcallmsr $vi27
};

// Instruction properties used by control-flow analysis and, later, by the JIT.
enum Flag : std::uint32_t {
    kNone = 0,
    kBranch = 1u << 0,      // conditional PC-relative branch
    kLikely = 1u << 1,      // branch-likely: the delay slot is annulled when not taken
    kJump = 1u << 2,        // unconditional direct jump (j / jal)
    kIndirect = 1u << 3,    // target in a register (jr / jalr)
    kLink = 1u << 4,        // writes a return address (jal, jalr, bltzal...)
    kDelaySlot = 1u << 5,   // the next instruction is a delay slot
    kLoad = 1u << 6,
    kStore = 1u << 7,
    kTrap = 1u << 8,        // conditional trap (teq, tgei...)
    kException = 1u << 9,   // syscall / break: always raises an exception
    kExceptionReturn = 1u << 10, // eret: no delay slot, leaves the current flow
    kVu0Macro = 1u << 11,   // COP2 macro-mode (VU0) operation
    kMmi = 1u << 12,        // R5900 multimedia / 128-bit integer operation
    kFpu = 1u << 13,        // COP1
    kCop0 = 1u << 14,       // COP0 / system control
};

// clang-format off
#define P3FES_R5900_OPS(X) \
    X(Invalid, "invalid", None, kNone) \
    /* SPECIAL */ \
    X(Sll, "sll", RdRtSa, kNone) X(Srl, "srl", RdRtSa, kNone) X(Sra, "sra", RdRtSa, kNone) \
    X(Sllv, "sllv", RdRtRs, kNone) X(Srlv, "srlv", RdRtRs, kNone) X(Srav, "srav", RdRtRs, kNone) \
    X(Jr, "jr", Rs, kIndirect | kDelaySlot) X(Jalr, "jalr", JalrRdRs, kIndirect | kLink | kDelaySlot) \
    X(Movz, "movz", RdRsRt, kNone) X(Movn, "movn", RdRsRt, kNone) \
    X(Syscall, "syscall", Code, kException) X(Break, "break", Code, kException) X(Sync, "sync", Sync, kNone) \
    X(Mfhi, "mfhi", Rd, kNone) X(Mthi, "mthi", Rs, kNone) X(Mflo, "mflo", Rd, kNone) X(Mtlo, "mtlo", Rs, kNone) \
    X(Dsllv, "dsllv", RdRtRs, kNone) X(Dsrlv, "dsrlv", RdRtRs, kNone) X(Dsrav, "dsrav", RdRtRs, kNone) \
    X(Mult, "mult", RdRsRt, kNone) X(Multu, "multu", RdRsRt, kNone) X(Div, "div", RsRt, kNone) X(Divu, "divu", RsRt, kNone) \
    X(Add, "add", RdRsRt, kNone) X(Addu, "addu", RdRsRt, kNone) X(Sub, "sub", RdRsRt, kNone) X(Subu, "subu", RdRsRt, kNone) \
    X(And, "and", RdRsRt, kNone) X(Or, "or", RdRsRt, kNone) X(Xor, "xor", RdRsRt, kNone) X(Nor, "nor", RdRsRt, kNone) \
    X(Mfsa, "mfsa", Rd, kNone) X(Mtsa, "mtsa", Rs, kNone) X(Slt, "slt", RdRsRt, kNone) X(Sltu, "sltu", RdRsRt, kNone) \
    X(Dadd, "dadd", RdRsRt, kNone) X(Daddu, "daddu", RdRsRt, kNone) X(Dsub, "dsub", RdRsRt, kNone) X(Dsubu, "dsubu", RdRsRt, kNone) \
    X(Tge, "tge", RsRt, kTrap) X(Tgeu, "tgeu", RsRt, kTrap) X(Tlt, "tlt", RsRt, kTrap) X(Tltu, "tltu", RsRt, kTrap) \
    X(Teq, "teq", RsRt, kTrap) X(Tne, "tne", RsRt, kTrap) \
    X(Dsll, "dsll", RdRtSa, kNone) X(Dsrl, "dsrl", RdRtSa, kNone) X(Dsra, "dsra", RdRtSa, kNone) \
    X(Dsll32, "dsll32", RdRtSa, kNone) X(Dsrl32, "dsrl32", RdRtSa, kNone) X(Dsra32, "dsra32", RdRtSa, kNone) \
    /* REGIMM */ \
    X(Bltz, "bltz", BranchRs, kBranch | kDelaySlot) X(Bgez, "bgez", BranchRs, kBranch | kDelaySlot) \
    X(Bltzl, "bltzl", BranchRs, kBranch | kLikely | kDelaySlot) X(Bgezl, "bgezl", BranchRs, kBranch | kLikely | kDelaySlot) \
    X(Tgei, "tgei", RsImmS, kTrap) X(Tgeiu, "tgeiu", RsImmS, kTrap) X(Tlti, "tlti", RsImmS, kTrap) \
    X(Tltiu, "tltiu", RsImmS, kTrap) X(Teqi, "teqi", RsImmS, kTrap) X(Tnei, "tnei", RsImmS, kTrap) \
    X(Bltzal, "bltzal", BranchRs, kBranch | kLink | kDelaySlot) X(Bgezal, "bgezal", BranchRs, kBranch | kLink | kDelaySlot) \
    X(Bltzall, "bltzall", BranchRs, kBranch | kLikely | kLink | kDelaySlot) \
    X(Bgezall, "bgezall", BranchRs, kBranch | kLikely | kLink | kDelaySlot) \
    X(Mtsab, "mtsab", RsImmS, kNone) X(Mtsah, "mtsah", RsImmS, kNone) \
    /* Primary opcodes */ \
    X(J, "j", JumpTarget, kJump | kDelaySlot) X(Jal, "jal", JumpTarget, kJump | kLink | kDelaySlot) \
    X(Beq, "beq", BranchRsRt, kBranch | kDelaySlot) X(Bne, "bne", BranchRsRt, kBranch | kDelaySlot) \
    X(Blez, "blez", BranchRs, kBranch | kDelaySlot) X(Bgtz, "bgtz", BranchRs, kBranch | kDelaySlot) \
    X(Addi, "addi", RtRsImmS, kNone) X(Addiu, "addiu", RtRsImmS, kNone) X(Slti, "slti", RtRsImmS, kNone) \
    X(Sltiu, "sltiu", RtRsImmS, kNone) X(Andi, "andi", RtRsImmU, kNone) X(Ori, "ori", RtRsImmU, kNone) \
    X(Xori, "xori", RtRsImmU, kNone) X(Lui, "lui", RtImmU, kNone) \
    X(Beql, "beql", BranchRsRt, kBranch | kLikely | kDelaySlot) X(Bnel, "bnel", BranchRsRt, kBranch | kLikely | kDelaySlot) \
    X(Blezl, "blezl", BranchRs, kBranch | kLikely | kDelaySlot) X(Bgtzl, "bgtzl", BranchRs, kBranch | kLikely | kDelaySlot) \
    X(Daddi, "daddi", RtRsImmS, kNone) X(Daddiu, "daddiu", RtRsImmS, kNone) \
    X(Ldl, "ldl", Mem, kLoad) X(Ldr, "ldr", Mem, kLoad) X(Lq, "lq", Mem, kLoad | kMmi) X(Sq, "sq", Mem, kStore | kMmi) \
    X(Lb, "lb", Mem, kLoad) X(Lh, "lh", Mem, kLoad) X(Lwl, "lwl", Mem, kLoad) X(Lw, "lw", Mem, kLoad) \
    X(Lbu, "lbu", Mem, kLoad) X(Lhu, "lhu", Mem, kLoad) X(Lwr, "lwr", Mem, kLoad) X(Lwu, "lwu", Mem, kLoad) \
    X(Sb, "sb", Mem, kStore) X(Sh, "sh", Mem, kStore) X(Swl, "swl", Mem, kStore) X(Sw, "sw", Mem, kStore) \
    X(Sdl, "sdl", Mem, kStore) X(Sdr, "sdr", Mem, kStore) X(Swr, "swr", Mem, kStore) X(Cache, "cache", OpMem, kCop0) \
    X(Lwc1, "lwc1", FtMem, kLoad | kFpu) X(Pref, "pref", OpMem, kNone) X(Lqc2, "lqc2", VfMem, kLoad) \
    X(Ld, "ld", Mem, kLoad) X(Swc1, "swc1", FtMem, kStore | kFpu) X(Sqc2, "sqc2", VfMem, kStore) X(Sd, "sd", Mem, kStore) \
    /* MMI (opcode 0x1C) */ \
    X(Madd, "madd", RdRsRt, kMmi) X(Maddu, "maddu", RdRsRt, kMmi) X(Plzcw, "plzcw", RdRs, kMmi) \
    X(Mfhi1, "mfhi1", Rd, kMmi) X(Mthi1, "mthi1", Rs, kMmi) X(Mflo1, "mflo1", Rd, kMmi) X(Mtlo1, "mtlo1", Rs, kMmi) \
    X(Mult1, "mult1", RdRsRt, kMmi) X(Multu1, "multu1", RdRsRt, kMmi) X(Div1, "div1", RsRt, kMmi) X(Divu1, "divu1", RsRt, kMmi) \
    X(Madd1, "madd1", RdRsRt, kMmi) X(Maddu1, "maddu1", RdRsRt, kMmi) \
    X(Pmfhl, "pmfhl", PmfhlRd, kMmi) X(Pmthl, "pmthl", PmthlRs, kMmi) \
    X(Psllh, "psllh", RdRtSa, kMmi) X(Psrlh, "psrlh", RdRtSa, kMmi) X(Psrah, "psrah", RdRtSa, kMmi) \
    X(Psllw, "psllw", RdRtSa, kMmi) X(Psrlw, "psrlw", RdRtSa, kMmi) X(Psraw, "psraw", RdRtSa, kMmi) \
    /* MMI0 */ \
    X(Paddw, "paddw", RdRsRt, kMmi) X(Psubw, "psubw", RdRsRt, kMmi) X(Pcgtw, "pcgtw", RdRsRt, kMmi) X(Pmaxw, "pmaxw", RdRsRt, kMmi) \
    X(Paddh, "paddh", RdRsRt, kMmi) X(Psubh, "psubh", RdRsRt, kMmi) X(Pcgth, "pcgth", RdRsRt, kMmi) X(Pmaxh, "pmaxh", RdRsRt, kMmi) \
    X(Paddb, "paddb", RdRsRt, kMmi) X(Psubb, "psubb", RdRsRt, kMmi) X(Pcgtb, "pcgtb", RdRsRt, kMmi) \
    X(Paddsw, "paddsw", RdRsRt, kMmi) X(Psubsw, "psubsw", RdRsRt, kMmi) X(Pextlw, "pextlw", RdRsRt, kMmi) X(Ppacw, "ppacw", RdRsRt, kMmi) \
    X(Paddsh, "paddsh", RdRsRt, kMmi) X(Psubsh, "psubsh", RdRsRt, kMmi) X(Pextlh, "pextlh", RdRsRt, kMmi) X(Ppach, "ppach", RdRsRt, kMmi) \
    X(Paddsb, "paddsb", RdRsRt, kMmi) X(Psubsb, "psubsb", RdRsRt, kMmi) X(Pextlb, "pextlb", RdRsRt, kMmi) X(Ppacb, "ppacb", RdRsRt, kMmi) \
    X(Pext5, "pext5", RdRt, kMmi) X(Ppac5, "ppac5", RdRt, kMmi) \
    /* MMI1 */ \
    X(Pabsw, "pabsw", RdRt, kMmi) X(Pceqw, "pceqw", RdRsRt, kMmi) X(Pminw, "pminw", RdRsRt, kMmi) X(Padsbh, "padsbh", RdRsRt, kMmi) \
    X(Pabsh, "pabsh", RdRt, kMmi) X(Pceqh, "pceqh", RdRsRt, kMmi) X(Pminh, "pminh", RdRsRt, kMmi) X(Pceqb, "pceqb", RdRsRt, kMmi) \
    X(Padduw, "padduw", RdRsRt, kMmi) X(Psubuw, "psubuw", RdRsRt, kMmi) X(Pextuw, "pextuw", RdRsRt, kMmi) \
    X(Padduh, "padduh", RdRsRt, kMmi) X(Psubuh, "psubuh", RdRsRt, kMmi) X(Pextuh, "pextuh", RdRsRt, kMmi) \
    X(Paddub, "paddub", RdRsRt, kMmi) X(Psubub, "psubub", RdRsRt, kMmi) X(Pextub, "pextub", RdRsRt, kMmi) X(Qfsrv, "qfsrv", RdRsRt, kMmi) \
    /* MMI2 */ \
    X(Pmaddw, "pmaddw", RdRsRt, kMmi) X(Psllvw, "psllvw", RdRtRs, kMmi) X(Psrlvw, "psrlvw", RdRtRs, kMmi) X(Pmsubw, "pmsubw", RdRsRt, kMmi) \
    X(Pmfhi, "pmfhi", Rd, kMmi) X(Pmflo, "pmflo", Rd, kMmi) X(Pinth, "pinth", RdRsRt, kMmi) X(Pmultw, "pmultw", RdRsRt, kMmi) \
    X(Pdivw, "pdivw", RsRt, kMmi) X(Pcpyld, "pcpyld", RdRsRt, kMmi) X(Pmaddh, "pmaddh", RdRsRt, kMmi) X(Phmadh, "phmadh", RdRsRt, kMmi) \
    X(Pand, "pand", RdRsRt, kMmi) X(Pxor, "pxor", RdRsRt, kMmi) X(Pmsubh, "pmsubh", RdRsRt, kMmi) X(Phmsbh, "phmsbh", RdRsRt, kMmi) \
    X(Pexeh, "pexeh", RdRt, kMmi) X(Prevh, "prevh", RdRt, kMmi) X(Pmulth, "pmulth", RdRsRt, kMmi) X(Pdivbw, "pdivbw", RsRt, kMmi) \
    X(Pexew, "pexew", RdRt, kMmi) X(Prot3w, "prot3w", RdRt, kMmi) \
    /* MMI3 */ \
    X(Pmadduw, "pmadduw", RdRsRt, kMmi) X(Psravw, "psravw", RdRtRs, kMmi) X(Pmthi, "pmthi", Rs, kMmi) X(Pmtlo, "pmtlo", Rs, kMmi) \
    X(Pinteh, "pinteh", RdRsRt, kMmi) X(Pmultuw, "pmultuw", RdRsRt, kMmi) X(Pdivuw, "pdivuw", RsRt, kMmi) X(Pcpyud, "pcpyud", RdRsRt, kMmi) \
    X(Por, "por", RdRsRt, kMmi) X(Pnor, "pnor", RdRsRt, kMmi) X(Pexch, "pexch", RdRt, kMmi) X(Pcpyh, "pcpyh", RdRt, kMmi) \
    X(Pexcw, "pexcw", RdRt, kMmi) \
    /* COP0 */ \
    X(Mfc0, "mfc0", Cop0RtRd, kCop0) X(Mtc0, "mtc0", Cop0RtRd, kCop0) \
    X(Bc0f, "bc0f", Branch, kBranch | kDelaySlot | kCop0) X(Bc0t, "bc0t", Branch, kBranch | kDelaySlot | kCop0) \
    X(Bc0fl, "bc0fl", Branch, kBranch | kLikely | kDelaySlot | kCop0) X(Bc0tl, "bc0tl", Branch, kBranch | kLikely | kDelaySlot | kCop0) \
    X(Tlbr, "tlbr", None, kCop0) X(Tlbwi, "tlbwi", None, kCop0) X(Tlbwr, "tlbwr", None, kCop0) X(Tlbp, "tlbp", None, kCop0) \
    X(Eret, "eret", None, kCop0 | kExceptionReturn) X(Ei, "ei", None, kCop0) X(Di, "di", None, kCop0) \
    /* COP1 */ \
    X(Mfc1, "mfc1", FpuRtFs, kFpu) X(Cfc1, "cfc1", FpuRtCs, kFpu) X(Mtc1, "mtc1", FpuRtFs, kFpu) X(Ctc1, "ctc1", FpuRtCs, kFpu) \
    X(Bc1f, "bc1f", Branch, kBranch | kDelaySlot | kFpu) X(Bc1t, "bc1t", Branch, kBranch | kDelaySlot | kFpu) \
    X(Bc1fl, "bc1fl", Branch, kBranch | kLikely | kDelaySlot | kFpu) X(Bc1tl, "bc1tl", Branch, kBranch | kLikely | kDelaySlot | kFpu) \
    X(AddS, "add.s", FdFsFt, kFpu) X(SubS, "sub.s", FdFsFt, kFpu) X(MulS, "mul.s", FdFsFt, kFpu) X(DivS, "div.s", FdFsFt, kFpu) \
    X(SqrtS, "sqrt.s", FdFt, kFpu) X(AbsS, "abs.s", FdFs, kFpu) X(MovS, "mov.s", FdFs, kFpu) X(NegS, "neg.s", FdFs, kFpu) \
    X(RsqrtS, "rsqrt.s", FdFsFt, kFpu) X(AddaS, "adda.s", FsFt, kFpu) X(SubaS, "suba.s", FsFt, kFpu) X(MulaS, "mula.s", FsFt, kFpu) \
    X(MaddS, "madd.s", FdFsFt, kFpu) X(MsubS, "msub.s", FdFsFt, kFpu) X(MaddaS, "madda.s", FsFt, kFpu) X(MsubaS, "msuba.s", FsFt, kFpu) \
    X(CvtWS, "cvt.w.s", FdFs, kFpu) X(MaxS, "max.s", FdFsFt, kFpu) X(MinS, "min.s", FdFsFt, kFpu) \
    X(CFS, "c.f.s", FsFt, kFpu) X(CEqS, "c.eq.s", FsFt, kFpu) X(CLtS, "c.lt.s", FsFt, kFpu) X(CLeS, "c.le.s", FsFt, kFpu) \
    X(CvtSW, "cvt.s.w", FdFs, kFpu) \
    /* COP2 transfers and branches */ \
    X(Qmfc2, "qmfc2", Cop2RtVf, kNone) X(Cfc2, "cfc2", Cop2RtVi, kNone) X(Qmtc2, "qmtc2", Cop2RtVf, kNone) X(Ctc2, "ctc2", Cop2RtVi, kNone) \
    X(Bc2f, "bc2f", Branch, kBranch | kDelaySlot) X(Bc2t, "bc2t", Branch, kBranch | kDelaySlot) \
    X(Bc2fl, "bc2fl", Branch, kBranch | kLikely | kDelaySlot) X(Bc2tl, "bc2tl", Branch, kBranch | kLikely | kDelaySlot) \
    /* VU0 macro mode, special1 (funct 0x00..0x3B) */ \
    X(VaddBc, "vadd", VuFdFsFtBc, kVu0Macro) X(VsubBc, "vsub", VuFdFsFtBc, kVu0Macro) \
    X(VmaddBc, "vmadd", VuFdFsFtBc, kVu0Macro) X(VmsubBc, "vmsub", VuFdFsFtBc, kVu0Macro) \
    X(VmaxBc, "vmax", VuFdFsFtBc, kVu0Macro) X(VminiBc, "vmini", VuFdFsFtBc, kVu0Macro) X(VmulBc, "vmul", VuFdFsFtBc, kVu0Macro) \
    X(VmulQ, "vmulq", VuFdFsQ, kVu0Macro) X(VmaxI, "vmaxi", VuFdFsI, kVu0Macro) X(VmulI, "vmuli", VuFdFsI, kVu0Macro) \
    X(VminiI, "vminii", VuFdFsI, kVu0Macro) X(VaddQ, "vaddq", VuFdFsQ, kVu0Macro) X(VmaddQ, "vmaddq", VuFdFsQ, kVu0Macro) \
    X(VaddI, "vaddi", VuFdFsI, kVu0Macro) X(VmaddI, "vmaddi", VuFdFsI, kVu0Macro) X(VsubQ, "vsubq", VuFdFsQ, kVu0Macro) \
    X(VmsubQ, "vmsubq", VuFdFsQ, kVu0Macro) X(VsubI, "vsubi", VuFdFsI, kVu0Macro) X(VmsubI, "vmsubi", VuFdFsI, kVu0Macro) \
    X(Vadd, "vadd", VuFdFsFt, kVu0Macro) X(Vmadd, "vmadd", VuFdFsFt, kVu0Macro) X(Vmul, "vmul", VuFdFsFt, kVu0Macro) \
    X(Vmax, "vmax", VuFdFsFt, kVu0Macro) X(Vsub, "vsub", VuFdFsFt, kVu0Macro) X(Vmsub, "vmsub", VuFdFsFt, kVu0Macro) \
    X(Vopmsub, "vopmsub", VuFdFsFt, kVu0Macro) X(Vmini, "vmini", VuFdFsFt, kVu0Macro) \
    X(Viadd, "viadd", VuIdIsIt, kVu0Macro) X(Visub, "visub", VuIdIsIt, kVu0Macro) X(Viaddi, "viaddi", VuItIsImm5, kVu0Macro) \
    X(Viand, "viand", VuIdIsIt, kVu0Macro) X(Vior, "vior", VuIdIsIt, kVu0Macro) \
    X(Vcallms, "vcallms", VuCallms, kVu0Macro) X(Vcallmsr, "vcallmsr", VuCallmsr, kVu0Macro) \
    /* VU0 macro mode, special2 (funct 0x3C..0x3F, index = sa * 4 + (funct & 3)) */ \
    X(VaddaBc, "vadda", VuAccFsFtBc, kVu0Macro) X(VsubaBc, "vsuba", VuAccFsFtBc, kVu0Macro) \
    X(VmaddaBc, "vmadda", VuAccFsFtBc, kVu0Macro) X(VmsubaBc, "vmsuba", VuAccFsFtBc, kVu0Macro) \
    X(Vitof0, "vitof0", VuFtFs, kVu0Macro) X(Vitof4, "vitof4", VuFtFs, kVu0Macro) X(Vitof12, "vitof12", VuFtFs, kVu0Macro) \
    X(Vitof15, "vitof15", VuFtFs, kVu0Macro) X(Vftoi0, "vftoi0", VuFtFs, kVu0Macro) X(Vftoi4, "vftoi4", VuFtFs, kVu0Macro) \
    X(Vftoi12, "vftoi12", VuFtFs, kVu0Macro) X(Vftoi15, "vftoi15", VuFtFs, kVu0Macro) \
    X(VmulaBc, "vmula", VuAccFsFtBc, kVu0Macro) X(VmulaQ, "vmulaq", VuAccFsQ, kVu0Macro) X(Vabs, "vabs", VuFtFs, kVu0Macro) \
    X(VmulaI, "vmulai", VuAccFsI, kVu0Macro) X(Vclipw, "vclipw", VuClip, kVu0Macro) \
    X(VaddaQ, "vaddaq", VuAccFsQ, kVu0Macro) X(VmaddaQ, "vmaddaq", VuAccFsQ, kVu0Macro) X(VaddaI, "vaddai", VuAccFsI, kVu0Macro) \
    X(VmaddaI, "vmaddai", VuAccFsI, kVu0Macro) X(VsubaQ, "vsubaq", VuAccFsQ, kVu0Macro) X(VmsubaQ, "vmsubaq", VuAccFsQ, kVu0Macro) \
    X(VsubaI, "vsubai", VuAccFsI, kVu0Macro) X(VmsubaI, "vmsubai", VuAccFsI, kVu0Macro) \
    X(Vadda, "vadda", VuAccFsFt, kVu0Macro) X(Vmadda, "vmadda", VuAccFsFt, kVu0Macro) X(Vmula, "vmula", VuAccFsFt, kVu0Macro) \
    X(Vsuba, "vsuba", VuAccFsFt, kVu0Macro) X(Vmsuba, "vmsuba", VuAccFsFt, kVu0Macro) X(Vopmula, "vopmula", VuAccFsFt, kVu0Macro) \
    X(Vnop, "vnop", None, kVu0Macro) X(Vmove, "vmove", VuFtFs, kVu0Macro) X(Vmr32, "vmr32", VuFtFs, kVu0Macro) \
    X(Vlqi, "vlqi", VuLoadInc, kVu0Macro) X(Vsqi, "vsqi", VuStoreInc, kVu0Macro) X(Vlqd, "vlqd", VuLoadDec, kVu0Macro) \
    X(Vsqd, "vsqd", VuStoreDec, kVu0Macro) X(Vdiv, "vdiv", VuDiv, kVu0Macro) X(Vsqrt, "vsqrt", VuSqrt, kVu0Macro) \
    X(Vrsqrt, "vrsqrt", VuDiv, kVu0Macro) X(Vwaitq, "vwaitq", None, kVu0Macro) X(Vmtir, "vmtir", VuMtir, kVu0Macro) \
    X(Vmfir, "vmfir", VuMfir, kVu0Macro) X(Vilwr, "vilwr", VuIlwr, kVu0Macro) X(Viswr, "viswr", VuIlwr, kVu0Macro) \
    X(Vrnext, "vrnext", VuRandFt, kVu0Macro) X(Vrget, "vrget", VuRandFt, kVu0Macro) X(Vrinit, "vrinit", VuRandFs, kVu0Macro) \
    X(Vrxor, "vrxor", VuRandFs, kVu0Macro)
// clang-format on

enum class Op : std::uint16_t {
#define P3FES_X(id, mnem, layout, flags) id,
    P3FES_R5900_OPS(P3FES_X)
#undef P3FES_X
        Count
};

struct OpInfo {
    std::string_view mnemonic; // base mnemonic; format() adds suffixes (.dest, bc, .i, sync.p...)
    Layout layout;
    std::uint32_t flags;
};

const OpInfo& info(Op op) noexcept;

struct Instruction {
    std::uint32_t word = 0;
    std::uint32_t address = 0;
    Op op = Op::Invalid;
    // Raw fields; meaning depends on the layout (for COP1, rt/rd/sa are ft/fs/fd).
    std::uint8_t rs = 0;
    std::uint8_t rt = 0;
    std::uint8_t rd = 0;
    std::uint8_t sa = 0;
    std::int32_t simm = 0;    // sign-extended 16-bit immediate
    std::uint32_t uimm = 0;   // zero-extended 16-bit immediate
    bool nonCanonical = false;

    bool valid() const noexcept { return op != Op::Invalid; }
    std::uint32_t flags() const noexcept { return info(op).flags; }
    bool has(std::uint32_t f) const noexcept { return (flags() & f) != 0; }
};

// Decodes one instruction word located at guest address `address`.
Instruction decode(std::uint32_t word, std::uint32_t address) noexcept;

// Target of a PC-relative branch or direct jump; empty for anything else (including jr/jalr).
std::optional<std::uint32_t> directTarget(const Instruction& insn) noexcept;

// True when control never continues to the next sequential instruction after this one (and its
// delay slot): j, jr, eret, and branches that are always taken (beq/beql with rs == rt, bgez/bgezl
// on $zero). Calls (jal, jalr, bgezal $zero) return and are not included. syscall/break are not
// included either: on the PS2 both normally return to the next instruction.
bool endsBlockUnconditionally(const Instruction& insn) noexcept;

// Disassembly text, e.g. "addiu   sp, sp, -0x30". Register names follow the o32/EE ABI.
std::string format(const Instruction& insn);

std::string_view gprName(unsigned index) noexcept;

} // namespace p3fes::mips
