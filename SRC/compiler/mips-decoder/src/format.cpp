// Disassembly text for decoded R5900 instructions. The output is for people and test oracles; no
// tool parses it back.
#include "p3fes/mips/r5900.hpp"

#include <array>
#include <cstdio>

namespace p3fes::mips {
namespace {

constexpr std::array<std::string_view, 32> kGpr = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra",
};

std::string hexSigned(std::int32_t v)
{
    char buf[24];
    if (v < 0) {
        std::snprintf(buf, sizeof buf, "-0x%X", static_cast<unsigned>(-static_cast<std::int64_t>(v)));
    } else {
        std::snprintf(buf, sizeof buf, "0x%X", static_cast<unsigned>(v));
    }
    return buf;
}

std::string hex(std::uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%X", v);
    return buf;
}

std::string addr(std::uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08X", v);
    return buf;
}

std::string reg(unsigned i) { return std::string(kGpr[i & 31u]); }
std::string fpr(unsigned i) { return "$f" + std::to_string(i & 31u); }
std::string vf(unsigned i) { return "$vf" + std::to_string(i & 31u); }
std::string vi(unsigned i) { return "$vi" + std::to_string(i & 31u); }

constexpr std::string_view kComponents = "xyzw";

std::string destSuffix(std::uint32_t word)
{
    std::string s = ".";
    const unsigned dest = (word >> 21) & 15u;
    for (unsigned c = 0; c < 4; ++c) {
        if ((dest & (8u >> c)) != 0) s += kComponents[c];
    }
    return s;
}

char fieldComponent(unsigned f) { return kComponents[f & 3u]; }

} // namespace

std::string_view gprName(unsigned index) noexcept { return kGpr[index & 31u]; }

std::string format(const Instruction& insn)
{
    const OpInfo& oi = info(insn.op);
    if (!insn.valid()) {
        char buf[32];
        std::snprintf(buf, sizeof buf, ".word   0x%08X", insn.word);
        return buf;
    }

    const std::uint32_t w = insn.word;
    std::string mnem(oi.mnemonic);
    std::string ops;
    auto add = [&ops](const std::string& s) {
        if (!ops.empty()) ops += ", ";
        ops += s;
    };
    const auto mem = [&](const std::string& first) { add(first + ", " + hexSigned(insn.simm) + "(" + reg(insn.rs) + ")"); };
    const auto target = [&] { return addr(directTarget(insn).value_or(0)); };
    const bool vuDest = (oi.flags & kVu0Macro) != 0;
    // VU0 fields: ft = bits 20..16, fs = 15..11, fd = 10..6.
    const unsigned ft = insn.rt, fs = insn.rd, fd = insn.sa;
    const unsigned fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;

    switch (oi.layout) {
    case Layout::None: break;
    case Layout::RdRsRt: add(reg(insn.rd)); add(reg(insn.rs)); add(reg(insn.rt)); break;
    case Layout::RdRtRs: add(reg(insn.rd)); add(reg(insn.rt)); add(reg(insn.rs)); break;
    case Layout::RdRtSa: add(reg(insn.rd)); add(reg(insn.rt)); add(std::to_string(insn.sa)); break;
    case Layout::RdRs: add(reg(insn.rd)); add(reg(insn.rs)); break;
    case Layout::RdRt: add(reg(insn.rd)); add(reg(insn.rt)); break;
    case Layout::Rd: add(reg(insn.rd)); break;
    case Layout::Rs: add(reg(insn.rs)); break;
    case Layout::RsRt: add(reg(insn.rs)); add(reg(insn.rt)); break;
    case Layout::RtRsImmS: add(reg(insn.rt)); add(reg(insn.rs)); add(hexSigned(insn.simm)); break;
    case Layout::RtRsImmU: add(reg(insn.rt)); add(reg(insn.rs)); add(hex(insn.uimm)); break;
    case Layout::RtImmU: add(reg(insn.rt)); add(hex(insn.uimm)); break;
    case Layout::RsImmS: add(reg(insn.rs)); add(hexSigned(insn.simm)); break;
    case Layout::Mem: mem(reg(insn.rt)); break;
    case Layout::FtMem: mem(fpr(insn.rt)); break;
    case Layout::VfMem: mem(vf(insn.rt)); break;
    case Layout::OpMem: mem(hex(insn.rt)); break;
    case Layout::BranchRsRt: add(reg(insn.rs)); add(reg(insn.rt)); add(target()); break;
    case Layout::BranchRs: add(reg(insn.rs)); add(target()); break;
    case Layout::Branch: add(target()); break;
    case Layout::JumpTarget: add(target()); break;
    case Layout::JalrRdRs:
        if (insn.rd != 31) add(reg(insn.rd));
        add(reg(insn.rs));
        break;
    case Layout::Code: {
        const std::uint32_t code = (w >> 6) & 0xFFFFFu;
        if (code != 0) add(hex(code));
        break;
    }
    case Layout::Sync: mnem += (insn.sa & 0x10u) != 0 ? ".p" : ".l"; break;
    case Layout::Cop0RtRd: add(reg(insn.rt)); add("$" + std::to_string(insn.rd)); break;
    case Layout::FpuRtFs: add(reg(insn.rt)); add(fpr(insn.rd)); break;
    case Layout::FpuRtCs: add(reg(insn.rt)); add("$fcr" + std::to_string(insn.rd)); break;
    case Layout::FdFsFt: add(fpr(insn.sa)); add(fpr(insn.rd)); add(fpr(insn.rt)); break;
    case Layout::FdFs: add(fpr(insn.sa)); add(fpr(insn.rd)); break;
    case Layout::FdFt: add(fpr(insn.sa)); add(fpr(insn.rt)); break;
    case Layout::FsFt: add(fpr(insn.rd)); add(fpr(insn.rt)); break;
    case Layout::Cop2RtVf:
    case Layout::Cop2RtVi:
        if ((w & 1u) != 0) mnem += ".i";
        add(reg(insn.rt));
        add(oi.layout == Layout::Cop2RtVf ? vf(insn.rd) : vi(insn.rd));
        break;
    case Layout::PmfhlRd: {
        constexpr std::array<std::string_view, 5> fmt = {".lw", ".uw", ".slw", ".lh", ".sh"};
        mnem += fmt[insn.sa < 5 ? insn.sa : 0];
        add(reg(insn.rd));
        break;
    }
    case Layout::PmthlRs: mnem += ".lw"; add(reg(insn.rs)); break;
    case Layout::VuFdFsFt: add(vf(fd)); add(vf(fs)); add(vf(ft)); break;
    case Layout::VuFdFsFtBc:
        mnem += fieldComponent(w);
        add(vf(fd)); add(vf(fs)); add(vf(ft) + fieldComponent(w));
        break;
    case Layout::VuFdFsQ: add(vf(fd)); add(vf(fs)); add("Q"); break;
    case Layout::VuFdFsI: add(vf(fd)); add(vf(fs)); add("I"); break;
    case Layout::VuAccFsFt: add("ACC"); add(vf(fs)); add(vf(ft)); break;
    case Layout::VuAccFsFtBc:
        mnem += fieldComponent(w);
        add("ACC"); add(vf(fs)); add(vf(ft) + fieldComponent(w));
        break;
    case Layout::VuAccFsQ: add("ACC"); add(vf(fs)); add("Q"); break;
    case Layout::VuAccFsI: add("ACC"); add(vf(fs)); add("I"); break;
    case Layout::VuFtFs: add(vf(ft)); add(vf(fs)); break;
    case Layout::VuClip: add(vf(fs)); add(vf(ft) + "w"); break;
    case Layout::VuDiv:
        add("Q"); add(vf(fs) + "." + fieldComponent(fsf)); add(vf(ft) + "." + fieldComponent(ftf));
        break;
    case Layout::VuSqrt: add("Q"); add(vf(ft) + "." + fieldComponent(ftf)); break;
    case Layout::VuLoadInc: add(vf(ft)); add("(" + vi(fs) + "++)"); break;
    case Layout::VuStoreInc: add(vf(fs)); add("(" + vi(ft) + "++)"); break;
    case Layout::VuLoadDec: add(vf(ft)); add("(--" + vi(fs) + ")"); break;
    case Layout::VuStoreDec: add(vf(fs)); add("(--" + vi(ft) + ")"); break;
    case Layout::VuMtir: add(vi(ft)); add(vf(fs) + "." + fieldComponent(fsf)); break;
    case Layout::VuMfir: add(vf(ft)); add(vi(fs)); break;
    case Layout::VuIlwr: add(vi(ft)); add("(" + vi(fs) + ")"); break;
    case Layout::VuRandFt: add(vf(ft)); add("R"); break;
    case Layout::VuRandFs: add("R"); add(vf(fs) + "." + fieldComponent(fsf)); break;
    case Layout::VuIdIsIt: add(vi(fd)); add(vi(fs)); add(vi(ft)); break;
    case Layout::VuItIsImm5: {
        const std::int32_t imm5 = (insn.sa & 0x10u) != 0 ? static_cast<std::int32_t>(insn.sa) - 32 : insn.sa;
        add(vi(ft)); add(vi(fs)); add(hexSigned(imm5));
        break;
    }
    case Layout::VuCallms: add(hex(((w >> 6) & 0x7FFFu) * 8u)); break;
    case Layout::VuCallmsr: add(vi(27)); break;
    }

    // Layouts whose VU0 instructions carry a dest mask.
    if (vuDest) {
        switch (oi.layout) {
        case Layout::VuFdFsFt: case Layout::VuFdFsFtBc: case Layout::VuFdFsQ: case Layout::VuFdFsI:
        case Layout::VuAccFsFt: case Layout::VuAccFsFtBc: case Layout::VuAccFsQ: case Layout::VuAccFsI:
        case Layout::VuFtFs: case Layout::VuLoadInc: case Layout::VuStoreInc: case Layout::VuLoadDec:
        case Layout::VuStoreDec: case Layout::VuMfir: case Layout::VuIlwr: case Layout::VuRandFt:
            mnem += destSuffix(w);
            break;
        case Layout::VuClip: mnem += ".xyz"; break;
        default: break;
        }
    }

    if (ops.empty()) return mnem;
    if (mnem.size() < 8) mnem.resize(8, ' ');
    else mnem += ' ';
    return mnem + ops;
}

} // namespace p3fes::mips
