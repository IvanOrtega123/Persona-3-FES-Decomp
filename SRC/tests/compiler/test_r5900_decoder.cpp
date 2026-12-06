// R5900 decoder tests: one vector per instruction (every Op except Invalid must appear), the
// undefined encodings, non-canonical fields, control-flow helpers and a robustness sweep.
//
// Expected words are built from the field layout in the EE Core Instruction Set Manual with the
// encoders below; a handful of literal words that appear in real PS2 code (nop, jr ra, the
// standard prologue/epilogue, vnop, vwaitq) anchor the encoders.
#include "../support/test_framework.hpp"

#include "p3fes/mips/r5900.hpp"

#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using namespace p3fes::mips;

namespace {

constexpr std::uint32_t kBase = 0x00100000u;

constexpr std::uint32_t R(std::uint32_t op, std::uint32_t rs, std::uint32_t rt, std::uint32_t rd, std::uint32_t sa,
                          std::uint32_t funct)
{
    return op << 26 | rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct;
}
constexpr std::uint32_t I(std::uint32_t op, std::uint32_t rs, std::uint32_t rt, std::uint32_t imm)
{
    return op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFFu);
}
// VU0 macro special1: dest, ft, fs, fd, funct.
constexpr std::uint32_t V1(std::uint32_t dest, std::uint32_t ft, std::uint32_t fs, std::uint32_t fd, std::uint32_t funct)
{
    return 0x12u << 26 | 1u << 25 | dest << 21 | ft << 16 | fs << 11 | fd << 6 | funct;
}
// VU0 macro special2: index = sa * 4 + (funct & 3).
constexpr std::uint32_t V2(std::uint32_t dest, std::uint32_t ft, std::uint32_t fs, std::uint32_t index)
{
    return 0x12u << 26 | 1u << 25 | dest << 21 | ft << 16 | fs << 11 | (index >> 2) << 6 | 0x3Cu | (index & 3u);
}

struct Vector {
    std::uint32_t word;
    Op op;
    const char* text;
};

// t0 = 8, t1 = 9, t2 = 10. Branch offsets of 4 words land on kBase + 4 + 16 = 0x00100014.
const std::vector<Vector>& vectors()
{
    static const std::vector<Vector> v = {
        // Literal words seen in real code.
        {0x00000000u, Op::Sll, "sll     zero, zero, 0"},
        {0x03E00008u, Op::Jr, "jr      ra"},
        {0x27BDFFF0u, Op::Addiu, "addiu   sp, sp, -0x10"},
        {0xAFBF0010u, Op::Sw, "sw      ra, 0x10(sp)"},
        {0x7BBF0000u, Op::Lq, "lq      ra, 0x0(sp)"},
        {0x7FBF0000u, Op::Sq, "sq      ra, 0x0(sp)"},
        {0xDFBF0000u, Op::Ld, "ld      ra, 0x0(sp)"},
        {0xFFBF0000u, Op::Sd, "sd      ra, 0x0(sp)"},
        {0x46000000u, Op::AddS, "add.s   $f0, $f0, $f0"},
        {0x4A0002FFu, Op::Vnop, "vnop"},
        {0x4A0003BFu, Op::Vwaitq, "vwaitq"},
        {0x0000000Cu, Op::Syscall, "syscall"},
        // SPECIAL
        {R(0, 0, 9, 8, 4, 0), Op::Sll, "sll     t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 2), Op::Srl, "srl     t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 3), Op::Sra, "sra     t0, t1, 4"},
        {R(0, 10, 9, 8, 0, 4), Op::Sllv, "sllv    t0, t1, t2"},
        {R(0, 10, 9, 8, 0, 6), Op::Srlv, "srlv    t0, t1, t2"},
        {R(0, 10, 9, 8, 0, 7), Op::Srav, "srav    t0, t1, t2"},
        {R(0, 2, 0, 31, 0, 9), Op::Jalr, "jalr    v0"},
        {R(0, 2, 0, 8, 0, 9), Op::Jalr, "jalr    t0, v0"},
        {R(0, 9, 10, 8, 0, 10), Op::Movz, "movz    t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 11), Op::Movn, "movn    t0, t1, t2"},
        {0x0000000Du, Op::Break, "break"},
        {(7u << 6) | 0x0Du, Op::Break, "break   0x7"},
        {0x0000000Fu, Op::Sync, "sync.l"},
        {0x0000040Fu, Op::Sync, "sync.p"},
        {R(0, 0, 0, 8, 0, 16), Op::Mfhi, "mfhi    t0"},
        {R(0, 8, 0, 0, 0, 17), Op::Mthi, "mthi    t0"},
        {R(0, 0, 0, 8, 0, 18), Op::Mflo, "mflo    t0"},
        {R(0, 8, 0, 0, 0, 19), Op::Mtlo, "mtlo    t0"},
        {R(0, 10, 9, 8, 0, 20), Op::Dsllv, "dsllv   t0, t1, t2"},
        {R(0, 10, 9, 8, 0, 22), Op::Dsrlv, "dsrlv   t0, t1, t2"},
        {R(0, 10, 9, 8, 0, 23), Op::Dsrav, "dsrav   t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 24), Op::Mult, "mult    t0, t1, t2"},
        {R(0, 9, 10, 0, 0, 25), Op::Multu, "multu   zero, t1, t2"},
        {R(0, 9, 10, 0, 0, 26), Op::Div, "div     t1, t2"},
        {R(0, 9, 10, 0, 0, 27), Op::Divu, "divu    t1, t2"},
        {R(0, 9, 10, 8, 0, 32), Op::Add, "add     t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 33), Op::Addu, "addu    t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 34), Op::Sub, "sub     t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 35), Op::Subu, "subu    t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 36), Op::And, "and     t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 37), Op::Or, "or      t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 38), Op::Xor, "xor     t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 39), Op::Nor, "nor     t0, t1, t2"},
        {R(0, 0, 0, 8, 0, 40), Op::Mfsa, "mfsa    t0"},
        {R(0, 8, 0, 0, 0, 41), Op::Mtsa, "mtsa    t0"},
        {R(0, 9, 10, 8, 0, 42), Op::Slt, "slt     t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 43), Op::Sltu, "sltu    t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 44), Op::Dadd, "dadd    t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 45), Op::Daddu, "daddu   t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 46), Op::Dsub, "dsub    t0, t1, t2"},
        {R(0, 9, 10, 8, 0, 47), Op::Dsubu, "dsubu   t0, t1, t2"},
        {R(0, 9, 10, 0, 0, 48), Op::Tge, "tge     t1, t2"},
        {R(0, 9, 10, 0, 0, 49), Op::Tgeu, "tgeu    t1, t2"},
        {R(0, 9, 10, 0, 0, 50), Op::Tlt, "tlt     t1, t2"},
        {R(0, 9, 10, 0, 0, 51), Op::Tltu, "tltu    t1, t2"},
        {R(0, 9, 10, 0, 0, 52), Op::Teq, "teq     t1, t2"},
        {R(0, 9, 10, 0, 0, 54), Op::Tne, "tne     t1, t2"},
        {R(0, 0, 9, 8, 4, 56), Op::Dsll, "dsll    t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 58), Op::Dsrl, "dsrl    t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 59), Op::Dsra, "dsra    t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 60), Op::Dsll32, "dsll32  t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 62), Op::Dsrl32, "dsrl32  t0, t1, 4"},
        {R(0, 0, 9, 8, 4, 63), Op::Dsra32, "dsra32  t0, t1, 4"},
        // REGIMM
        {I(1, 8, 0, 4), Op::Bltz, "bltz    t0, 0x00100014"},
        {I(1, 8, 1, 4), Op::Bgez, "bgez    t0, 0x00100014"},
        {I(1, 8, 2, 4), Op::Bltzl, "bltzl   t0, 0x00100014"},
        {I(1, 8, 3, 4), Op::Bgezl, "bgezl   t0, 0x00100014"},
        {I(1, 8, 8, 0xFFFF), Op::Tgei, "tgei    t0, -0x1"},
        {I(1, 8, 9, 5), Op::Tgeiu, "tgeiu   t0, 0x5"},
        {I(1, 8, 10, 5), Op::Tlti, "tlti    t0, 0x5"},
        {I(1, 8, 11, 5), Op::Tltiu, "tltiu   t0, 0x5"},
        {I(1, 8, 12, 5), Op::Teqi, "teqi    t0, 0x5"},
        {I(1, 8, 14, 5), Op::Tnei, "tnei    t0, 0x5"},
        {I(1, 8, 16, 4), Op::Bltzal, "bltzal  t0, 0x00100014"},
        {I(1, 8, 17, 4), Op::Bgezal, "bgezal  t0, 0x00100014"},
        {I(1, 8, 18, 4), Op::Bltzall, "bltzall t0, 0x00100014"},
        {I(1, 8, 19, 4), Op::Bgezall, "bgezall t0, 0x00100014"},
        {I(1, 8, 24, 3), Op::Mtsab, "mtsab   t0, 0x3"},
        {I(1, 8, 25, 3), Op::Mtsah, "mtsah   t0, 0x3"},
        // Primary opcodes
        {0x08000000u | (0x00123450u >> 2), Op::J, "j       0x00123450"},
        {0x0C000000u | (0x00123450u >> 2), Op::Jal, "jal     0x00123450"},
        {I(4, 8, 9, 4), Op::Beq, "beq     t0, t1, 0x00100014"},
        {I(4, 0, 0, 0xFFFF), Op::Beq, "beq     zero, zero, 0x00100000"},
        {I(5, 8, 9, 4), Op::Bne, "bne     t0, t1, 0x00100014"},
        {I(6, 8, 0, 4), Op::Blez, "blez    t0, 0x00100014"},
        {I(7, 8, 0, 4), Op::Bgtz, "bgtz    t0, 0x00100014"},
        {I(8, 9, 8, 0xFFF0), Op::Addi, "addi    t0, t1, -0x10"},
        {I(10, 9, 8, 0x10), Op::Slti, "slti    t0, t1, 0x10"},
        {I(11, 9, 8, 0x10), Op::Sltiu, "sltiu   t0, t1, 0x10"},
        {I(12, 9, 8, 0xFF00), Op::Andi, "andi    t0, t1, 0xFF00"},
        {I(13, 9, 8, 0xFF00), Op::Ori, "ori     t0, t1, 0xFF00"},
        {I(14, 9, 8, 0xFF00), Op::Xori, "xori    t0, t1, 0xFF00"},
        {I(15, 0, 8, 0x8000), Op::Lui, "lui     t0, 0x8000"},
        {I(20, 8, 9, 4), Op::Beql, "beql    t0, t1, 0x00100014"},
        {I(21, 8, 9, 4), Op::Bnel, "bnel    t0, t1, 0x00100014"},
        {I(22, 8, 0, 4), Op::Blezl, "blezl   t0, 0x00100014"},
        {I(23, 8, 0, 4), Op::Bgtzl, "bgtzl   t0, 0x00100014"},
        {I(24, 9, 8, 0xFFF0), Op::Daddi, "daddi   t0, t1, -0x10"},
        {I(25, 9, 8, 0xFFF0), Op::Daddiu, "daddiu  t0, t1, -0x10"},
        {I(26, 29, 8, 0x17), Op::Ldl, "ldl     t0, 0x17(sp)"},
        {I(27, 29, 8, 0x10), Op::Ldr, "ldr     t0, 0x10(sp)"},
        {I(32, 4, 8, 1), Op::Lb, "lb      t0, 0x1(a0)"},
        {I(33, 4, 8, 2), Op::Lh, "lh      t0, 0x2(a0)"},
        {I(34, 4, 8, 3), Op::Lwl, "lwl     t0, 0x3(a0)"},
        {I(35, 4, 8, 0xFFFC), Op::Lw, "lw      t0, -0x4(a0)"},
        {I(36, 4, 8, 1), Op::Lbu, "lbu     t0, 0x1(a0)"},
        {I(37, 4, 8, 2), Op::Lhu, "lhu     t0, 0x2(a0)"},
        {I(38, 4, 8, 0), Op::Lwr, "lwr     t0, 0x0(a0)"},
        {I(39, 4, 8, 4), Op::Lwu, "lwu     t0, 0x4(a0)"},
        {I(40, 4, 8, 1), Op::Sb, "sb      t0, 0x1(a0)"},
        {I(41, 4, 8, 2), Op::Sh, "sh      t0, 0x2(a0)"},
        {I(42, 4, 8, 3), Op::Swl, "swl     t0, 0x3(a0)"},
        {I(44, 4, 8, 7), Op::Sdl, "sdl     t0, 0x7(a0)"},
        {I(45, 4, 8, 0), Op::Sdr, "sdr     t0, 0x0(a0)"},
        {I(46, 4, 8, 0), Op::Swr, "swr     t0, 0x0(a0)"},
        {I(47, 4, 0x18, 0), Op::Cache, "cache   0x18, 0x0(a0)"},
        {I(49, 29, 0, 8), Op::Lwc1, "lwc1    $f0, 0x8(sp)"},
        {I(51, 4, 0, 0), Op::Pref, "pref    0x0, 0x0(a0)"},
        {I(54, 4, 1, 0x10), Op::Lqc2, "lqc2    $vf1, 0x10(a0)"},
        {I(57, 29, 12, 8), Op::Swc1, "swc1    $f12, 0x8(sp)"},
        {I(62, 4, 1, 0x10), Op::Sqc2, "sqc2    $vf1, 0x10(a0)"},
        // MMI
        {R(28, 9, 10, 8, 0, 0), Op::Madd, "madd    t0, t1, t2"},
        {R(28, 9, 10, 8, 0, 1), Op::Maddu, "maddu   t0, t1, t2"},
        {R(28, 9, 0, 8, 0, 4), Op::Plzcw, "plzcw   t0, t1"},
        {R(28, 0, 0, 8, 0, 16), Op::Mfhi1, "mfhi1   t0"},
        {R(28, 8, 0, 0, 0, 17), Op::Mthi1, "mthi1   t0"},
        {R(28, 0, 0, 8, 0, 18), Op::Mflo1, "mflo1   t0"},
        {R(28, 8, 0, 0, 0, 19), Op::Mtlo1, "mtlo1   t0"},
        {R(28, 9, 10, 8, 0, 24), Op::Mult1, "mult1   t0, t1, t2"},
        {R(28, 9, 10, 8, 0, 25), Op::Multu1, "multu1  t0, t1, t2"},
        {R(28, 9, 10, 0, 0, 26), Op::Div1, "div1    t1, t2"},
        {R(28, 9, 10, 0, 0, 27), Op::Divu1, "divu1   t1, t2"},
        {R(28, 9, 10, 8, 0, 32), Op::Madd1, "madd1   t0, t1, t2"},
        {R(28, 9, 10, 8, 0, 33), Op::Maddu1, "maddu1  t0, t1, t2"},
        {R(28, 0, 0, 8, 0, 48), Op::Pmfhl, "pmfhl.lw t0"},
        {R(28, 0, 0, 8, 2, 48), Op::Pmfhl, "pmfhl.slw t0"},
        {R(28, 8, 0, 0, 0, 49), Op::Pmthl, "pmthl.lw t0"},
        {R(28, 0, 9, 8, 3, 52), Op::Psllh, "psllh   t0, t1, 3"},
        {R(28, 0, 9, 8, 3, 54), Op::Psrlh, "psrlh   t0, t1, 3"},
        {R(28, 0, 9, 8, 3, 55), Op::Psrah, "psrah   t0, t1, 3"},
        {R(28, 0, 9, 8, 3, 60), Op::Psllw, "psllw   t0, t1, 3"},
        {R(28, 0, 9, 8, 3, 62), Op::Psrlw, "psrlw   t0, t1, 3"},
        {R(28, 0, 9, 8, 3, 63), Op::Psraw, "psraw   t0, t1, 3"},
        // MMI0 (funct 0x08, sub-op in sa)
        {R(28, 9, 10, 8, 0, 8), Op::Paddw, "paddw   t0, t1, t2"},
        {R(28, 9, 10, 8, 1, 8), Op::Psubw, "psubw   t0, t1, t2"},
        {R(28, 9, 10, 8, 2, 8), Op::Pcgtw, "pcgtw   t0, t1, t2"},
        {R(28, 9, 10, 8, 3, 8), Op::Pmaxw, "pmaxw   t0, t1, t2"},
        {R(28, 9, 10, 8, 4, 8), Op::Paddh, "paddh   t0, t1, t2"},
        {R(28, 9, 10, 8, 5, 8), Op::Psubh, "psubh   t0, t1, t2"},
        {R(28, 9, 10, 8, 6, 8), Op::Pcgth, "pcgth   t0, t1, t2"},
        {R(28, 9, 10, 8, 7, 8), Op::Pmaxh, "pmaxh   t0, t1, t2"},
        {R(28, 9, 10, 8, 8, 8), Op::Paddb, "paddb   t0, t1, t2"},
        {R(28, 9, 10, 8, 9, 8), Op::Psubb, "psubb   t0, t1, t2"},
        {R(28, 9, 10, 8, 10, 8), Op::Pcgtb, "pcgtb   t0, t1, t2"},
        {R(28, 9, 10, 8, 16, 8), Op::Paddsw, "paddsw  t0, t1, t2"},
        {R(28, 9, 10, 8, 17, 8), Op::Psubsw, "psubsw  t0, t1, t2"},
        {R(28, 9, 10, 8, 18, 8), Op::Pextlw, "pextlw  t0, t1, t2"},
        {R(28, 9, 10, 8, 19, 8), Op::Ppacw, "ppacw   t0, t1, t2"},
        {R(28, 9, 10, 8, 20, 8), Op::Paddsh, "paddsh  t0, t1, t2"},
        {R(28, 9, 10, 8, 21, 8), Op::Psubsh, "psubsh  t0, t1, t2"},
        {R(28, 9, 10, 8, 22, 8), Op::Pextlh, "pextlh  t0, t1, t2"},
        {R(28, 9, 10, 8, 23, 8), Op::Ppach, "ppach   t0, t1, t2"},
        {R(28, 9, 10, 8, 24, 8), Op::Paddsb, "paddsb  t0, t1, t2"},
        {R(28, 9, 10, 8, 25, 8), Op::Psubsb, "psubsb  t0, t1, t2"},
        {R(28, 9, 10, 8, 26, 8), Op::Pextlb, "pextlb  t0, t1, t2"},
        {R(28, 9, 10, 8, 27, 8), Op::Ppacb, "ppacb   t0, t1, t2"},
        {R(28, 0, 10, 8, 30, 8), Op::Pext5, "pext5   t0, t2"},
        {R(28, 0, 10, 8, 31, 8), Op::Ppac5, "ppac5   t0, t2"},
        // MMI1 (funct 0x28)
        {R(28, 0, 10, 8, 1, 40), Op::Pabsw, "pabsw   t0, t2"},
        {R(28, 9, 10, 8, 2, 40), Op::Pceqw, "pceqw   t0, t1, t2"},
        {R(28, 9, 10, 8, 3, 40), Op::Pminw, "pminw   t0, t1, t2"},
        {R(28, 9, 10, 8, 4, 40), Op::Padsbh, "padsbh  t0, t1, t2"},
        {R(28, 0, 10, 8, 5, 40), Op::Pabsh, "pabsh   t0, t2"},
        {R(28, 9, 10, 8, 6, 40), Op::Pceqh, "pceqh   t0, t1, t2"},
        {R(28, 9, 10, 8, 7, 40), Op::Pminh, "pminh   t0, t1, t2"},
        {R(28, 9, 10, 8, 10, 40), Op::Pceqb, "pceqb   t0, t1, t2"},
        {R(28, 9, 10, 8, 16, 40), Op::Padduw, "padduw  t0, t1, t2"},
        {R(28, 9, 10, 8, 17, 40), Op::Psubuw, "psubuw  t0, t1, t2"},
        {R(28, 9, 10, 8, 18, 40), Op::Pextuw, "pextuw  t0, t1, t2"},
        {R(28, 9, 10, 8, 20, 40), Op::Padduh, "padduh  t0, t1, t2"},
        {R(28, 9, 10, 8, 21, 40), Op::Psubuh, "psubuh  t0, t1, t2"},
        {R(28, 9, 10, 8, 22, 40), Op::Pextuh, "pextuh  t0, t1, t2"},
        {R(28, 9, 10, 8, 24, 40), Op::Paddub, "paddub  t0, t1, t2"},
        {R(28, 9, 10, 8, 25, 40), Op::Psubub, "psubub  t0, t1, t2"},
        {R(28, 9, 10, 8, 26, 40), Op::Pextub, "pextub  t0, t1, t2"},
        {R(28, 9, 10, 8, 27, 40), Op::Qfsrv, "qfsrv   t0, t1, t2"},
        // MMI2 (funct 0x09)
        {R(28, 9, 10, 8, 0, 9), Op::Pmaddw, "pmaddw  t0, t1, t2"},
        {R(28, 10, 9, 8, 2, 9), Op::Psllvw, "psllvw  t0, t1, t2"},
        {R(28, 10, 9, 8, 3, 9), Op::Psrlvw, "psrlvw  t0, t1, t2"},
        {R(28, 9, 10, 8, 4, 9), Op::Pmsubw, "pmsubw  t0, t1, t2"},
        {R(28, 0, 0, 8, 8, 9), Op::Pmfhi, "pmfhi   t0"},
        {R(28, 0, 0, 8, 9, 9), Op::Pmflo, "pmflo   t0"},
        {R(28, 9, 10, 8, 10, 9), Op::Pinth, "pinth   t0, t1, t2"},
        {R(28, 9, 10, 8, 12, 9), Op::Pmultw, "pmultw  t0, t1, t2"},
        {R(28, 9, 10, 0, 13, 9), Op::Pdivw, "pdivw   t1, t2"},
        {R(28, 9, 10, 8, 14, 9), Op::Pcpyld, "pcpyld  t0, t1, t2"},
        {R(28, 9, 10, 8, 16, 9), Op::Pmaddh, "pmaddh  t0, t1, t2"},
        {R(28, 9, 10, 8, 17, 9), Op::Phmadh, "phmadh  t0, t1, t2"},
        {R(28, 9, 10, 8, 18, 9), Op::Pand, "pand    t0, t1, t2"},
        {R(28, 9, 10, 8, 19, 9), Op::Pxor, "pxor    t0, t1, t2"},
        {R(28, 9, 10, 8, 20, 9), Op::Pmsubh, "pmsubh  t0, t1, t2"},
        {R(28, 9, 10, 8, 21, 9), Op::Phmsbh, "phmsbh  t0, t1, t2"},
        {R(28, 0, 10, 8, 26, 9), Op::Pexeh, "pexeh   t0, t2"},
        {R(28, 0, 10, 8, 27, 9), Op::Prevh, "prevh   t0, t2"},
        {R(28, 9, 10, 8, 28, 9), Op::Pmulth, "pmulth  t0, t1, t2"},
        {R(28, 9, 10, 0, 29, 9), Op::Pdivbw, "pdivbw  t1, t2"},
        {R(28, 0, 10, 8, 30, 9), Op::Pexew, "pexew   t0, t2"},
        {R(28, 0, 10, 8, 31, 9), Op::Prot3w, "prot3w  t0, t2"},
        // MMI3 (funct 0x29)
        {R(28, 9, 10, 8, 0, 41), Op::Pmadduw, "pmadduw t0, t1, t2"},
        {R(28, 10, 9, 8, 3, 41), Op::Psravw, "psravw  t0, t1, t2"},
        {R(28, 8, 0, 0, 8, 41), Op::Pmthi, "pmthi   t0"},
        {R(28, 8, 0, 0, 9, 41), Op::Pmtlo, "pmtlo   t0"},
        {R(28, 9, 10, 8, 10, 41), Op::Pinteh, "pinteh  t0, t1, t2"},
        {R(28, 9, 10, 8, 12, 41), Op::Pmultuw, "pmultuw t0, t1, t2"},
        {R(28, 9, 10, 0, 13, 41), Op::Pdivuw, "pdivuw  t1, t2"},
        {R(28, 9, 10, 8, 14, 41), Op::Pcpyud, "pcpyud  t0, t1, t2"},
        {R(28, 9, 10, 8, 18, 41), Op::Por, "por     t0, t1, t2"},
        {R(28, 9, 10, 8, 19, 41), Op::Pnor, "pnor    t0, t1, t2"},
        {R(28, 0, 10, 8, 26, 41), Op::Pexch, "pexch   t0, t2"},
        {R(28, 0, 10, 8, 27, 41), Op::Pcpyh, "pcpyh   t0, t2"},
        {R(28, 0, 10, 8, 30, 41), Op::Pexcw, "pexcw   t0, t2"},
        // COP0
        {R(16, 0, 8, 12, 0, 0), Op::Mfc0, "mfc0    t0, $12"},
        {R(16, 4, 8, 12, 0, 0), Op::Mtc0, "mtc0    t0, $12"},
        {I(16, 8, 0, 4), Op::Bc0f, "bc0f    0x00100014"},
        {I(16, 8, 1, 4), Op::Bc0t, "bc0t    0x00100014"},
        {I(16, 8, 2, 4), Op::Bc0fl, "bc0fl   0x00100014"},
        {I(16, 8, 3, 4), Op::Bc0tl, "bc0tl   0x00100014"},
        {0x42000001u, Op::Tlbr, "tlbr"},
        {0x42000002u, Op::Tlbwi, "tlbwi"},
        {0x42000006u, Op::Tlbwr, "tlbwr"},
        {0x42000008u, Op::Tlbp, "tlbp"},
        {0x42000018u, Op::Eret, "eret"},
        {0x42000038u, Op::Ei, "ei"},
        {0x42000039u, Op::Di, "di"},
        // COP1
        {R(17, 0, 8, 12, 0, 0), Op::Mfc1, "mfc1    t0, $f12"},
        {R(17, 2, 8, 31, 0, 0), Op::Cfc1, "cfc1    t0, $fcr31"},
        {R(17, 4, 8, 12, 0, 0), Op::Mtc1, "mtc1    t0, $f12"},
        {R(17, 6, 8, 31, 0, 0), Op::Ctc1, "ctc1    t0, $fcr31"},
        {I(17, 8, 0, 4), Op::Bc1f, "bc1f    0x00100014"},
        {I(17, 8, 1, 4), Op::Bc1t, "bc1t    0x00100014"},
        {I(17, 8, 2, 4), Op::Bc1fl, "bc1fl   0x00100014"},
        {I(17, 8, 3, 4), Op::Bc1tl, "bc1tl   0x00100014"},
        {R(17, 16, 2, 1, 0, 1), Op::SubS, "sub.s   $f0, $f1, $f2"},
        {R(17, 16, 2, 1, 0, 2), Op::MulS, "mul.s   $f0, $f1, $f2"},
        {R(17, 16, 2, 1, 0, 3), Op::DivS, "div.s   $f0, $f1, $f2"},
        {R(17, 16, 2, 0, 0, 4), Op::SqrtS, "sqrt.s  $f0, $f2"},
        {R(17, 16, 0, 1, 0, 5), Op::AbsS, "abs.s   $f0, $f1"},
        {R(17, 16, 0, 1, 0, 6), Op::MovS, "mov.s   $f0, $f1"},
        {R(17, 16, 0, 1, 0, 7), Op::NegS, "neg.s   $f0, $f1"},
        {R(17, 16, 2, 1, 0, 22), Op::RsqrtS, "rsqrt.s $f0, $f1, $f2"},
        {R(17, 16, 2, 1, 0, 24), Op::AddaS, "adda.s  $f1, $f2"},
        {R(17, 16, 2, 1, 0, 25), Op::SubaS, "suba.s  $f1, $f2"},
        {R(17, 16, 2, 1, 0, 26), Op::MulaS, "mula.s  $f1, $f2"},
        {R(17, 16, 2, 1, 3, 28), Op::MaddS, "madd.s  $f3, $f1, $f2"},
        {R(17, 16, 2, 1, 3, 29), Op::MsubS, "msub.s  $f3, $f1, $f2"},
        {R(17, 16, 2, 1, 0, 30), Op::MaddaS, "madda.s $f1, $f2"},
        {R(17, 16, 2, 1, 0, 31), Op::MsubaS, "msuba.s $f1, $f2"},
        {R(17, 16, 0, 1, 0, 36), Op::CvtWS, "cvt.w.s $f0, $f1"},
        {R(17, 16, 2, 1, 0, 40), Op::MaxS, "max.s   $f0, $f1, $f2"},
        {R(17, 16, 2, 1, 0, 41), Op::MinS, "min.s   $f0, $f1, $f2"},
        {R(17, 16, 2, 1, 0, 48), Op::CFS, "c.f.s   $f1, $f2"},
        {R(17, 16, 2, 1, 0, 50), Op::CEqS, "c.eq.s  $f1, $f2"},
        {R(17, 16, 2, 1, 0, 52), Op::CLtS, "c.lt.s  $f1, $f2"},
        {R(17, 16, 2, 1, 0, 54), Op::CLeS, "c.le.s  $f1, $f2"},
        {R(17, 20, 0, 1, 0, 32), Op::CvtSW, "cvt.s.w $f0, $f1"},
        // COP2 transfers and branches
        {R(18, 1, 8, 1, 0, 0), Op::Qmfc2, "qmfc2   t0, $vf1"},
        {R(18, 1, 8, 1, 0, 1), Op::Qmfc2, "qmfc2.i t0, $vf1"},
        {R(18, 2, 8, 1, 0, 0), Op::Cfc2, "cfc2    t0, $vi1"},
        {R(18, 5, 8, 1, 0, 0), Op::Qmtc2, "qmtc2   t0, $vf1"},
        {R(18, 6, 8, 1, 0, 0), Op::Ctc2, "ctc2    t0, $vi1"},
        {I(18, 8, 0, 4), Op::Bc2f, "bc2f    0x00100014"},
        {I(18, 8, 1, 4), Op::Bc2t, "bc2t    0x00100014"},
        {I(18, 8, 2, 4), Op::Bc2fl, "bc2fl   0x00100014"},
        {I(18, 8, 3, 4), Op::Bc2tl, "bc2tl   0x00100014"},
        // VU0 macro special1 (dest xyzw = 0xF, ft = 2, fs = 1, fd = 3)
        {V1(15, 2, 1, 3, 1), Op::VaddBc, "vaddy.xyzw $vf3, $vf1, $vf2y"},
        {V1(15, 2, 1, 3, 4), Op::VsubBc, "vsubx.xyzw $vf3, $vf1, $vf2x"},
        {V1(15, 2, 1, 3, 10), Op::VmaddBc, "vmaddz.xyzw $vf3, $vf1, $vf2z"},
        {V1(15, 2, 1, 3, 15), Op::VmsubBc, "vmsubw.xyzw $vf3, $vf1, $vf2w"},
        {V1(15, 2, 1, 3, 16), Op::VmaxBc, "vmaxx.xyzw $vf3, $vf1, $vf2x"},
        {V1(15, 2, 1, 3, 20), Op::VminiBc, "vminix.xyzw $vf3, $vf1, $vf2x"},
        {V1(8, 2, 1, 3, 27), Op::VmulBc, "vmulw.x $vf3, $vf1, $vf2w"},
        {V1(15, 0, 1, 3, 28), Op::VmulQ, "vmulq.xyzw $vf3, $vf1, Q"},
        {V1(15, 0, 1, 3, 29), Op::VmaxI, "vmaxi.xyzw $vf3, $vf1, I"},
        {V1(15, 0, 1, 3, 30), Op::VmulI, "vmuli.xyzw $vf3, $vf1, I"},
        {V1(15, 0, 1, 3, 31), Op::VminiI, "vminii.xyzw $vf3, $vf1, I"},
        {V1(15, 0, 1, 3, 32), Op::VaddQ, "vaddq.xyzw $vf3, $vf1, Q"},
        {V1(15, 0, 1, 3, 33), Op::VmaddQ, "vmaddq.xyzw $vf3, $vf1, Q"},
        {V1(15, 0, 1, 3, 34), Op::VaddI, "vaddi.xyzw $vf3, $vf1, I"},
        {V1(15, 0, 1, 3, 35), Op::VmaddI, "vmaddi.xyzw $vf3, $vf1, I"},
        {V1(15, 0, 1, 3, 36), Op::VsubQ, "vsubq.xyzw $vf3, $vf1, Q"},
        {V1(15, 0, 1, 3, 37), Op::VmsubQ, "vmsubq.xyzw $vf3, $vf1, Q"},
        {V1(15, 0, 1, 3, 38), Op::VsubI, "vsubi.xyzw $vf3, $vf1, I"},
        {V1(15, 0, 1, 3, 39), Op::VmsubI, "vmsubi.xyzw $vf3, $vf1, I"},
        {V1(15, 2, 1, 3, 40), Op::Vadd, "vadd.xyzw $vf3, $vf1, $vf2"},
        {V1(15, 2, 1, 3, 41), Op::Vmadd, "vmadd.xyzw $vf3, $vf1, $vf2"},
        {V1(15, 2, 1, 3, 42), Op::Vmul, "vmul.xyzw $vf3, $vf1, $vf2"},
        {V1(15, 2, 1, 3, 43), Op::Vmax, "vmax.xyzw $vf3, $vf1, $vf2"},
        {V1(15, 2, 1, 3, 44), Op::Vsub, "vsub.xyzw $vf3, $vf1, $vf2"},
        {V1(15, 2, 1, 3, 45), Op::Vmsub, "vmsub.xyzw $vf3, $vf1, $vf2"},
        {V1(14, 2, 1, 3, 46), Op::Vopmsub, "vopmsub.xyz $vf3, $vf1, $vf2"},
        {V1(15, 2, 1, 3, 47), Op::Vmini, "vmini.xyzw $vf3, $vf1, $vf2"},
        {V1(0, 2, 1, 3, 48), Op::Viadd, "viadd   $vi3, $vi1, $vi2"},
        {V1(0, 2, 1, 3, 49), Op::Visub, "visub   $vi3, $vi1, $vi2"},
        {V1(0, 2, 1, 31, 50), Op::Viaddi, "viaddi  $vi2, $vi1, -0x1"},
        {V1(0, 2, 1, 3, 52), Op::Viand, "viand   $vi3, $vi1, $vi2"},
        {V1(0, 2, 1, 3, 53), Op::Vior, "vior    $vi3, $vi1, $vi2"},
        {0x4A000000u | (0x10u << 6) | 56u, Op::Vcallms, "vcallms 0x80"},
        {V1(0, 0, 27, 0, 57), Op::Vcallmsr, "vcallmsr $vi27"},
        // VU0 macro special2 (dest xyzw, ft = 2, fs = 1)
        {V2(15, 2, 1, 0), Op::VaddaBc, "vaddax.xyzw ACC, $vf1, $vf2x"},
        {V2(15, 2, 1, 5), Op::VsubaBc, "vsubay.xyzw ACC, $vf1, $vf2y"},
        {V2(15, 2, 1, 10), Op::VmaddaBc, "vmaddaz.xyzw ACC, $vf1, $vf2z"},
        {V2(15, 2, 1, 15), Op::VmsubaBc, "vmsubaw.xyzw ACC, $vf1, $vf2w"},
        {V2(15, 2, 1, 16), Op::Vitof0, "vitof0.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 17), Op::Vitof4, "vitof4.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 18), Op::Vitof12, "vitof12.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 19), Op::Vitof15, "vitof15.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 20), Op::Vftoi0, "vftoi0.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 21), Op::Vftoi4, "vftoi4.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 22), Op::Vftoi12, "vftoi12.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 23), Op::Vftoi15, "vftoi15.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 24), Op::VmulaBc, "vmulax.xyzw ACC, $vf1, $vf2x"},
        {V2(15, 0, 1, 28), Op::VmulaQ, "vmulaq.xyzw ACC, $vf1, Q"},
        {V2(15, 2, 1, 29), Op::Vabs, "vabs.xyzw $vf2, $vf1"},
        {V2(15, 0, 1, 30), Op::VmulaI, "vmulai.xyzw ACC, $vf1, I"},
        {V2(14, 2, 1, 31), Op::Vclipw, "vclipw.xyz $vf1, $vf2w"},
        {V2(15, 0, 1, 32), Op::VaddaQ, "vaddaq.xyzw ACC, $vf1, Q"},
        {V2(15, 0, 1, 33), Op::VmaddaQ, "vmaddaq.xyzw ACC, $vf1, Q"},
        {V2(15, 0, 1, 34), Op::VaddaI, "vaddai.xyzw ACC, $vf1, I"},
        {V2(15, 0, 1, 35), Op::VmaddaI, "vmaddai.xyzw ACC, $vf1, I"},
        {V2(15, 0, 1, 36), Op::VsubaQ, "vsubaq.xyzw ACC, $vf1, Q"},
        {V2(15, 0, 1, 37), Op::VmsubaQ, "vmsubaq.xyzw ACC, $vf1, Q"},
        {V2(15, 0, 1, 38), Op::VsubaI, "vsubai.xyzw ACC, $vf1, I"},
        {V2(15, 0, 1, 39), Op::VmsubaI, "vmsubai.xyzw ACC, $vf1, I"},
        {V2(15, 2, 1, 40), Op::Vadda, "vadda.xyzw ACC, $vf1, $vf2"},
        {V2(15, 2, 1, 41), Op::Vmadda, "vmadda.xyzw ACC, $vf1, $vf2"},
        {V2(15, 2, 1, 42), Op::Vmula, "vmula.xyzw ACC, $vf1, $vf2"},
        {V2(15, 2, 1, 44), Op::Vsuba, "vsuba.xyzw ACC, $vf1, $vf2"},
        {V2(15, 2, 1, 45), Op::Vmsuba, "vmsuba.xyzw ACC, $vf1, $vf2"},
        {V2(14, 2, 1, 46), Op::Vopmula, "vopmula.xyz ACC, $vf1, $vf2"},
        {V2(15, 2, 1, 48), Op::Vmove, "vmove.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 49), Op::Vmr32, "vmr32.xyzw $vf2, $vf1"},
        {V2(15, 2, 1, 52), Op::Vlqi, "vlqi.xyzw $vf2, ($vi1++)"},
        {V2(15, 2, 1, 53), Op::Vsqi, "vsqi.xyzw $vf1, ($vi2++)"},
        {V2(15, 2, 1, 54), Op::Vlqd, "vlqd.xyzw $vf2, (--$vi1)"},
        {V2(15, 2, 1, 55), Op::Vsqd, "vsqd.xyzw $vf1, (--$vi2)"},
        {V2(15, 2, 1, 56), Op::Vdiv, "vdiv    Q, $vf1.w, $vf2.w"},
        {V2(6, 2, 1, 56), Op::Vdiv, "vdiv    Q, $vf1.z, $vf2.y"},
        {V2(15, 2, 0, 57), Op::Vsqrt, "vsqrt   Q, $vf2.w"},
        {V2(15, 2, 1, 58), Op::Vrsqrt, "vrsqrt  Q, $vf1.w, $vf2.w"},
        {V2(15, 2, 1, 60), Op::Vmtir, "vmtir   $vi2, $vf1.w"},
        {V2(15, 2, 1, 61), Op::Vmfir, "vmfir.xyzw $vf2, $vi1"},
        {V2(8, 2, 1, 62), Op::Vilwr, "vilwr.x $vi2, ($vi1)"},
        {V2(8, 2, 1, 63), Op::Viswr, "viswr.x $vi2, ($vi1)"},
        {V2(15, 2, 0, 64), Op::Vrnext, "vrnext.xyzw $vf2, R"},
        {V2(15, 2, 0, 65), Op::Vrget, "vrget.xyzw $vf2, R"},
        {V2(1, 0, 1, 66), Op::Vrinit, "vrinit  R, $vf1.y"},
        {V2(1, 0, 1, 67), Op::Vrxor, "vrxor   R, $vf1.y"},
    };
    return v;
}

} // namespace

TEST_CASE("r5900: every vector decodes to its op and text")
{
    for (const auto& v : vectors()) {
        const Instruction insn = decode(v.word, kBase);
        if (insn.op != v.op || format(insn) != v.text) {
            throw p3fes::test::Failure("word 0x" + [&] {
                char b[16];
                std::snprintf(b, sizeof b, "%08X", v.word);
                return std::string(b);
            }() + ": expected '" + v.text + "', got '" + format(insn) + "'");
        }
        CHECK(!insn.nonCanonical);
    }
}

TEST_CASE("r5900: every defined instruction has a test vector")
{
    std::set<Op> covered;
    for (const auto& v : vectors()) covered.insert(v.op);
    for (std::uint16_t i = 1; i < static_cast<std::uint16_t>(Op::Count); ++i) {
        const auto op = static_cast<Op>(i);
        if (covered.count(op) == 0) {
            throw p3fes::test::Failure("no vector for '" + std::string(info(op).mnemonic) + "' (op " + std::to_string(i) + ")");
        }
    }
}

TEST_CASE("r5900: encodings the EE does not define are invalid")
{
    const std::uint32_t invalid[] = {
        19u << 26, 29u << 26, 48u << 26, 50u << 26, 52u << 26, 53u << 26, 56u << 26, 58u << 26, 60u << 26, 61u << 26,
        R(0, 0, 0, 0, 0, 1), R(0, 0, 0, 0, 0, 5), R(0, 0, 0, 0, 0, 14), R(0, 0, 0, 0, 0, 21), R(0, 9, 10, 0, 0, 28),
        R(0, 9, 10, 0, 0, 30), R(0, 0, 0, 0, 0, 53), R(0, 0, 0, 0, 0, 55), R(0, 0, 0, 0, 0, 57), R(0, 0, 0, 0, 0, 61),
        I(1, 8, 4, 0), I(1, 8, 31, 0),
        R(28, 0, 0, 0, 0, 2), R(28, 0, 0, 0, 0, 5), R(28, 0, 0, 0, 11, 8), R(28, 0, 0, 0, 0, 40),
        R(28, 0, 0, 0, 1, 9), R(28, 0, 0, 0, 1, 41), R(28, 0, 0, 8, 5, 48), R(28, 8, 0, 0, 1, 49),
        R(16, 1, 0, 0, 0, 0), R(16, 16, 0, 0, 0, 0), I(16, 8, 4, 0),
        R(17, 17, 0, 0, 0, 0), R(17, 21, 0, 0, 0, 32), R(17, 16, 0, 0, 0, 8), R(17, 20, 0, 0, 0, 0),
        R(18, 0, 0, 0, 0, 0), I(18, 8, 4, 0), V1(0, 0, 0, 0, 0x33), V2(0, 0, 0, 43), V2(0, 0, 0, 68),
    };
    for (const std::uint32_t w : invalid) {
        const Instruction insn = decode(w, kBase);
        CHECK(!insn.valid());
        CHECK(format(insn).rfind(".word", 0) == 0);
    }
}

TEST_CASE("r5900: unused fields mark an instruction non-canonical")
{
    CHECK(decode(0x00200000u, kBase).op == Op::Sll);          // rs set on sll
    CHECK(decode(0x00200000u, kBase).nonCanonical);
    CHECK(decode(R(0, 9, 10, 8, 1, 33), kBase).nonCanonical); // sa set on addu
    CHECK(decode(R(0, 31, 0, 8, 0, 8), kBase).nonCanonical);  // rd set on jr
    CHECK(decode(R(0, 0, 0, 0, 1, 15), kBase).nonCanonical);  // unknown sync type
    CHECK(decode(I(15, 1, 8, 0), kBase).nonCanonical);         // rs set on lui
    CHECK(decode(R(17, 16, 3, 1, 0, 6), kBase).nonCanonical); // ft set on mov.s
    CHECK(!decode(R(0, 9, 10, 8, 0, 24), kBase).nonCanonical); // 3-operand mult is canonical
}

TEST_CASE("r5900: direct targets and block ends")
{
    // A jump keeps the upper 4 bits of the delay-slot address.
    const Instruction j = decode(0x08000000u | (0x00000100u >> 2), 0x0FFFFFFCu);
    CHECK(directTarget(j) == 0x10000100u);
    const Instruction back = decode(I(5, 8, 9, 0xFFFE), 0x00100010u); // bne back by 2 words
    CHECK(directTarget(back) == 0x0010000Cu);
    CHECK(!directTarget(decode(0x03E00008u, kBase)).has_value());
    CHECK(!directTarget(decode(0x27BDFFF0u, kBase)).has_value());

    CHECK(endsBlockUnconditionally(decode(0x03E00008u, kBase)));                 // jr ra
    CHECK(endsBlockUnconditionally(decode(0x08040000u, kBase)));                 // j
    CHECK(endsBlockUnconditionally(decode(I(4, 0, 0, 4), kBase)));               // b
    CHECK(endsBlockUnconditionally(decode(I(1, 0, 1, 4), kBase)));               // bgez zero
    CHECK(endsBlockUnconditionally(decode(0x42000018u, kBase)));                 // eret
    CHECK(!endsBlockUnconditionally(decode(0x0C040000u, kBase)));                // jal
    CHECK(!endsBlockUnconditionally(decode(R(0, 2, 0, 31, 0, 9), kBase)));       // jalr
    CHECK(!endsBlockUnconditionally(decode(I(1, 0, 17, 4), kBase)));             // bal
    CHECK(!endsBlockUnconditionally(decode(I(4, 8, 9, 4), kBase)));              // beq t0, t1

    const Instruction likely = decode(I(21, 8, 9, 4), kBase);
    CHECK(likely.has(kBranch) && likely.has(kLikely) && likely.has(kDelaySlot));
    CHECK(decode(0x0C040000u, kBase).has(kLink));
    CHECK(!decode(0x42000018u, kBase).has(kDelaySlot));
}

TEST_CASE("r5900: sweep decodes and formats without faults")
{
    // Every opcode x rs x funct x sa with fixed rt/rd, plus pseudo-random words.
    std::size_t valid = 0;
    for (std::uint32_t op = 0; op < 64; ++op) {
        for (std::uint32_t rs = 0; rs < 32; ++rs) {
            for (std::uint32_t funct = 0; funct < 64; ++funct) {
                for (std::uint32_t sa = 0; sa < 32; ++sa) {
                    const std::uint32_t w = R(op, rs, 5, 7, sa, funct);
                    const Instruction insn = decode(w, kBase);
                    if (insn.valid()) {
                        ++valid;
                        CHECK(!info(insn.op).mnemonic.empty());
                    }
                    if ((sa & 7u) == 0) CHECK(!format(insn).empty());
                }
            }
        }
    }
    CHECK(valid > 0);
    std::uint32_t x = 0x12345678u;
    for (int i = 0; i < 100000; ++i) {
        x = x * 1664525u + 1013904223u;
        CHECK(!format(decode(x, x & ~3u)).empty());
    }
}
