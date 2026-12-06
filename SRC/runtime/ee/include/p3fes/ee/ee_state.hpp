// Guest architectural state of the PlayStation 2 Emotion Engine core (MIPS R5900).
//
// This header describes WHAT the guest-visible state is, not how instructions change it: the
// reference interpreter and the JIT (docs/jit-design.md) both operate on one EEState. Because
// generated code addresses fields by byte offset, the layout is fixed, standard-layout and checked
// with static_assert below; the offsets are exported in EEStateLayout for codegen.
//
// Conventions (see docs/ee-state.md for sources and open questions):
//   * Every value is stored as raw guest bits. Floating-point registers are bit patterns
//     (std::uint32_t), never host floats, because the EE FPU and VU are not IEEE 754 compliant
//     (no NaN/Inf, denormals flushed, different rounding) and a host float round trip could
//     silently change a value.
//   * 128-bit quantities (GPRs, HI/LO, VU vectors) are stored least-significant lane first, which
//     is also the guest's little-endian memory order. All supported hosts are little-endian.
//   * Hardwired registers ($zero, $vf0, $vi0) are stored like any other register. Writers
//     (interpreter, JIT) are responsible for discarding writes; EEState::enforceHardwired() restores
//     them and is cheap enough to call after every instruction in debug builds.
//   * Nothing here models timing beyond a retired-instruction counter.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace p3fes::ee {

static_assert(std::endian::native == std::endian::little,
              "EEState stores 128-bit guest values in host memory in guest (little-endian) lane order");

// ---------------------------------------------------------------------------------------------
// 128-bit general-purpose register
// ---------------------------------------------------------------------------------------------

// One R5900 GPR. Conventional MIPS instructions see the low 64 bits (lane ud[0]); MMI instructions
// and lq/sq see all 128 bits. Lane accessors index from the least-significant end, matching the
// EE manual's numbering (e.g. "word 0" is bits 31..0).
struct alignas(16) GuestGpr {
    std::uint64_t ud[2]{0, 0};

    [[nodiscard]] constexpr std::uint64_t u64(unsigned lane = 0) const noexcept { return ud[lane & 1u]; }
    [[nodiscard]] constexpr std::int64_t s64(unsigned lane = 0) const noexcept
    {
        return static_cast<std::int64_t>(ud[lane & 1u]);
    }
    [[nodiscard]] constexpr std::uint32_t u32(unsigned lane = 0) const noexcept
    {
        return static_cast<std::uint32_t>(ud[(lane >> 1) & 1u] >> ((lane & 1u) * 32u));
    }
    [[nodiscard]] constexpr std::int32_t s32(unsigned lane = 0) const noexcept
    {
        return static_cast<std::int32_t>(u32(lane));
    }
    [[nodiscard]] constexpr std::uint16_t u16(unsigned lane) const noexcept
    {
        return static_cast<std::uint16_t>(ud[(lane >> 2) & 1u] >> ((lane & 3u) * 16u));
    }
    [[nodiscard]] constexpr std::uint8_t u8(unsigned lane) const noexcept
    {
        return static_cast<std::uint8_t>(ud[(lane >> 3) & 1u] >> ((lane & 7u) * 8u));
    }

    constexpr void setU64(unsigned lane, std::uint64_t v) noexcept { ud[lane & 1u] = v; }
    constexpr void setU32(unsigned lane, std::uint32_t v) noexcept
    {
        std::uint64_t& d = ud[(lane >> 1) & 1u];
        const unsigned shift = (lane & 1u) * 32u;
        d = (d & ~(std::uint64_t{0xFFFFFFFFu} << shift)) | (std::uint64_t{v} << shift);
    }
    constexpr void setU16(unsigned lane, std::uint16_t v) noexcept
    {
        std::uint64_t& d = ud[(lane >> 2) & 1u];
        const unsigned shift = (lane & 3u) * 16u;
        d = (d & ~(std::uint64_t{0xFFFFu} << shift)) | (std::uint64_t{v} << shift);
    }
    constexpr void setU8(unsigned lane, std::uint8_t v) noexcept
    {
        std::uint64_t& d = ud[(lane >> 3) & 1u];
        const unsigned shift = (lane & 7u) * 8u;
        d = (d & ~(std::uint64_t{0xFFu} << shift)) | (std::uint64_t{v} << shift);
    }

    // Conventional 32-bit MIPS result write: the low doubleword receives the sign-extended value;
    // the upper doubleword is left unchanged (the R5900 does not touch bits 127..64 on non-MMI ops).
    constexpr void setSext32(std::uint32_t v) noexcept
    {
        ud[0] = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(v)));
    }

    friend constexpr bool operator==(const GuestGpr&, const GuestGpr&) = default;
};
static_assert(sizeof(GuestGpr) == 16 && alignof(GuestGpr) == 16);
static_assert(std::is_standard_layout_v<GuestGpr> && std::is_trivially_copyable_v<GuestGpr>);

// A VU floating-point vector register: lanes x, y, z, w (lane 0 = x), as raw single-precision bits.
struct alignas(16) GuestVector {
    std::uint32_t f[4]{0, 0, 0, 0};

    [[nodiscard]] constexpr std::uint32_t x() const noexcept { return f[0]; }
    [[nodiscard]] constexpr std::uint32_t y() const noexcept { return f[1]; }
    [[nodiscard]] constexpr std::uint32_t z() const noexcept { return f[2]; }
    [[nodiscard]] constexpr std::uint32_t w() const noexcept { return f[3]; }

    friend constexpr bool operator==(const GuestVector&, const GuestVector&) = default;
};
static_assert(sizeof(GuestVector) == 16 && alignof(GuestVector) == 16);

// Bit-pattern conversions. Only for diagnostics and tests: arithmetic must implement the EE
// rounding/clamping rules explicitly instead of trusting host IEEE behaviour.
[[nodiscard]] constexpr float bitsToFloat(std::uint32_t bits) noexcept { return std::bit_cast<float>(bits); }
[[nodiscard]] constexpr std::uint32_t floatToBits(float value) noexcept { return std::bit_cast<std::uint32_t>(value); }

// ---------------------------------------------------------------------------------------------
// COP0 (system control)
// ---------------------------------------------------------------------------------------------

// COP0 register numbers as encoded in mfc0/mtc0 rd (EE Core User's Manual, ch. 6).
enum class Cop0Reg : std::uint8_t {
    Index = 0,
    Random = 1,
    EntryLo0 = 2,
    EntryLo1 = 3,
    Context = 4,
    PageMask = 5,
    Wired = 6,
    // 7 reserved
    BadVAddr = 8,
    Count = 9,
    EntryHi = 10,
    Compare = 11,
    Status = 12,
    Cause = 13,
    EPC = 14,
    PRId = 15,
    Config = 16,
    // 17..22 reserved
    BadPAddr = 23,
    Debug = 24,  // breakpoint control; sub-registers selected by the low bits of the instruction
    Perf = 25,   // performance counters; sub-registers selected likewise
    // 26, 27 reserved
    TagLo = 28,
    TagHi = 29,
    ErrorEPC = 30,
    // 31 reserved
};

// Status register bits.
namespace status {
inline constexpr std::uint32_t IE = 1u << 0;    // interrupt enable
inline constexpr std::uint32_t EXL = 1u << 1;   // exception level
inline constexpr std::uint32_t ERL = 1u << 2;   // error level
inline constexpr std::uint32_t KSU_SHIFT = 3;   // 2 bits: 0 kernel, 1 supervisor, 2 user
inline constexpr std::uint32_t KSU_MASK = 3u << KSU_SHIFT;
inline constexpr std::uint32_t IM2 = 1u << 10;  // INT0 (INTC)
inline constexpr std::uint32_t IM3 = 1u << 11;  // INT1 (DMAC)
inline constexpr std::uint32_t BEM = 1u << 12;  // bus error mask
inline constexpr std::uint32_t IM7 = 1u << 15;  // COP0 timer (Count == Compare)
inline constexpr std::uint32_t EIE = 1u << 16;  // enable IE bit
inline constexpr std::uint32_t EDI = 1u << 17;  // EI/DI usable in user/supervisor mode
inline constexpr std::uint32_t CH = 1u << 18;   // cache hit on last CACHE op
inline constexpr std::uint32_t BEV = 1u << 22;  // bootstrap exception vectors
inline constexpr std::uint32_t DEV = 1u << 23;  // bootstrap debug vectors
inline constexpr std::uint32_t CU0 = 1u << 28;
inline constexpr std::uint32_t CU1 = 1u << 29;
inline constexpr std::uint32_t CU2 = 1u << 30;
inline constexpr std::uint32_t CU3 = 1u << 31;
} // namespace status

// Cause register fields.
namespace cause {
inline constexpr std::uint32_t EXCCODE_SHIFT = 2;
inline constexpr std::uint32_t EXCCODE_MASK = 0x1Fu << EXCCODE_SHIFT;
inline constexpr std::uint32_t IP2 = 1u << 10;
inline constexpr std::uint32_t IP3 = 1u << 11;
inline constexpr std::uint32_t IP7 = 1u << 15;
inline constexpr std::uint32_t EXC2_SHIFT = 16;  // level-2 exception code (3 bits)
inline constexpr std::uint32_t EXC2_MASK = 7u << EXC2_SHIFT;
inline constexpr std::uint32_t CE_SHIFT = 28;    // coprocessor number for CpU
inline constexpr std::uint32_t CE_MASK = 3u << CE_SHIFT;
inline constexpr std::uint32_t BD2 = 1u << 30;   // level-2 exception in delay slot
inline constexpr std::uint32_t BD = 1u << 31;    // level-1 exception in delay slot
} // namespace cause

// Level-1 exception codes written to Cause.ExcCode.
enum class ExcCode : std::uint8_t {
    Int = 0,
    Mod = 1,
    TLBL = 2,
    TLBS = 3,
    AdEL = 4,
    AdES = 5,
    IBE = 6,
    DBE = 7,
    Sys = 8,
    Bp = 9,
    RI = 10,
    CpU = 11,
    Ov = 12,
    Tr = 13,
};

// One of the 48 joint TLB entries, in the register format tlbr/tlbwi use.
struct TlbEntry {
    std::uint32_t pageMask = 0;
    std::uint32_t entryHi = 0;
    std::uint32_t entryLo0 = 0;
    std::uint32_t entryLo1 = 0;

    friend constexpr bool operator==(const TlbEntry&, const TlbEntry&) = default;
};
static_assert(sizeof(TlbEntry) == 16);

inline constexpr std::size_t kTlbEntries = 48;

struct Cop0State {
    // Indexed by the mfc0/mtc0 register number. Reserved numbers are kept so that the index is the
    // encoding; their contents are unspecified on hardware and stay zero here.
    std::uint32_t r[32]{};

    // Sub-registers of $24 (breakpoint control) and $25 (performance counters); mfc0/mtc0 on
    // those numbers select one through the low bits of the instruction (docs/mips-r5900.md notes
    // that the decoder does not split them yet).
    std::uint32_t bpc = 0;   // breakpoint control
    std::uint32_t iab = 0;   // instruction address breakpoint
    std::uint32_t iabm = 0;  // ... mask
    std::uint32_t dab = 0;   // data address breakpoint
    std::uint32_t dabm = 0;  // ... mask
    std::uint32_t dvb = 0;   // data value breakpoint
    std::uint32_t dvbm = 0;  // ... mask
    std::uint32_t pccr = 0;  // performance counter control
    std::uint32_t pcr0 = 0;
    std::uint32_t pcr1 = 0;
    std::uint32_t pad0[2]{};

    TlbEntry tlb[kTlbEntries]{};

    [[nodiscard]] constexpr std::uint32_t& operator[](Cop0Reg reg) noexcept { return r[static_cast<unsigned>(reg)]; }
    [[nodiscard]] constexpr std::uint32_t operator[](Cop0Reg reg) const noexcept
    {
        return r[static_cast<unsigned>(reg)];
    }

    friend constexpr bool operator==(const Cop0State&, const Cop0State&) = default;
};

// ---------------------------------------------------------------------------------------------
// COP1 (FPU)
// ---------------------------------------------------------------------------------------------

// FCR31 (control/status) bits of the EE FPU. The EE has no rounding-mode or enable fields: it
// always rounds toward zero and never traps.
namespace fcr31 {
inline constexpr std::uint32_t SU = 1u << 3;   // sticky underflow
inline constexpr std::uint32_t SO = 1u << 4;   // sticky overflow
inline constexpr std::uint32_t SD = 1u << 5;   // sticky divide by zero
inline constexpr std::uint32_t SI = 1u << 6;   // sticky invalid
inline constexpr std::uint32_t U = 1u << 14;   // underflow (last operation)
inline constexpr std::uint32_t O = 1u << 15;   // overflow
inline constexpr std::uint32_t D = 1u << 16;   // divide by zero
inline constexpr std::uint32_t I = 1u << 17;   // invalid
inline constexpr std::uint32_t C = 1u << 23;   // condition (c.*.s result, read by bc1t/bc1f)
} // namespace fcr31

struct FpuState {
    std::uint32_t fpr[32]{};  // $f0..$f31, raw single-precision bits
    std::uint32_t acc = 0;    // accumulator used by adda/madd/msub...
    std::uint32_t fcr0 = 0;   // implementation/revision (read-only)
    std::uint32_t fcr31 = 0;  // control/status
    std::uint32_t pad0 = 0;

    friend constexpr bool operator==(const FpuState&, const FpuState&) = default;
};

// ---------------------------------------------------------------------------------------------
// COP2 (VU0 in macro mode)
// ---------------------------------------------------------------------------------------------

// cfc2/ctc2 register numbers. 0..15 are the integer registers vi0..vi15; 16..31 are VU0 control
// registers (VU User's Manual, "Macro mode registers").
enum class Vu0Ctrl : std::uint8_t {
    Status = 16,
    MAC = 17,
    Clipping = 18,
    // 19 reserved
    R = 20,
    I = 21,
    Q = 22,
    // 23..25 reserved
    TPC = 26,
    CMSAR0 = 27,
    FBRST = 28,
    VPU_STAT = 29,
    // 30 reserved
    CMSAR1 = 31,
};

struct Vu0State {
    GuestVector vf[32]{};  // $vf0..$vf31; vf0 is hardwired to (0, 0, 0, 1.0)
    GuestVector acc{};     // ACC
    // cfc2/ctc2 space: [0..15] = vi0..vi15 (16-bit values, zero-extended; vi0 hardwired to 0),
    // [16..31] = control registers named by Vu0Ctrl. R holds the 23-bit random mantissa with the
    // exponent bits of 1.0; I and Q hold raw float bits.
    std::uint32_t ccr[32]{};

    [[nodiscard]] constexpr std::uint32_t& operator[](Vu0Ctrl reg) noexcept { return ccr[static_cast<unsigned>(reg)]; }
    [[nodiscard]] constexpr std::uint32_t operator[](Vu0Ctrl reg) const noexcept
    {
        return ccr[static_cast<unsigned>(reg)];
    }
    [[nodiscard]] constexpr std::uint16_t vi(unsigned index) const noexcept
    {
        return static_cast<std::uint16_t>(ccr[index & 15u]);
    }

    friend constexpr bool operator==(const Vu0State&, const Vu0State&) = default;
};

inline constexpr std::uint32_t kFloatOne = 0x3F800000u;  // 1.0f, vf0.w and the R exponent

// ---------------------------------------------------------------------------------------------
// The whole EE core
// ---------------------------------------------------------------------------------------------

struct alignas(16) EEState {
    GuestGpr gpr[32];  // $zero..$ra

    // HI/LO are 128-bit on the R5900: the low doubleword is the pipeline-0 HI/LO used by
    // mult/div/madd/mfhi/mflo; the high doubleword is HI1/LO1 used by mult1/div1/madd1/mfhi1/mflo1.
    // pmfhi/pmflo/pmthi/pmtlo and pmfhl/pmthl access all 128 bits.
    GuestGpr hi;
    GuestGpr lo;

    std::uint32_t sa = 0;  // shift-amount register (mtsa/mfsa/mtsab/mtsah, used by qfsrv)

    // Control flow. `pc` is the address of the next instruction to execute. `nextPc` is the
    // address after it: pc + 4 normally, or the branch target when `pc` is a delay slot of a taken
    // branch. `inDelaySlot` is non-zero while executing a delay-slot instruction, so that an
    // exception there can set Cause.BD and EPC = branch address.
    std::uint32_t pc = 0;
    std::uint32_t nextPc = 4;
    std::uint32_t inDelaySlot = 0;

    Cop0State cop0;
    FpuState fpu;
    Vu0State vu0;

    std::uint64_t retired = 0;      // retired guest instructions (the only notion of time here)
    std::uint32_t exitReason = 0;   // why the executor returned; values owned by the executor
    std::uint32_t pad0 = 0;

    // GPR helpers. Index 0 is legal: reads return the stored value (normally zero).
    [[nodiscard]] constexpr GuestGpr& r(unsigned index) noexcept { return gpr[index & 31u]; }
    [[nodiscard]] constexpr const GuestGpr& r(unsigned index) const noexcept { return gpr[index & 31u]; }

    // HI1/LO1 views (the upper halves of HI/LO).
    [[nodiscard]] constexpr std::uint64_t hi0() const noexcept { return hi.ud[0]; }
    [[nodiscard]] constexpr std::uint64_t lo0() const noexcept { return lo.ud[0]; }
    [[nodiscard]] constexpr std::uint64_t hi1() const noexcept { return hi.ud[1]; }
    [[nodiscard]] constexpr std::uint64_t lo1() const noexcept { return lo.ud[1]; }

    // Restores $zero = 0, $vf0 = (0,0,0,1), $vi0 = 0.
    constexpr void enforceHardwired() noexcept
    {
        gpr[0] = GuestGpr{};
        vu0.vf[0] = GuestVector{{0, 0, 0, kFloatOne}};
        vu0.ccr[0] = 0;
    }

    friend constexpr bool operator==(const EEState&, const EEState&) = default;
};

static_assert(std::is_standard_layout_v<EEState>, "codegen addresses EEState by offset");
static_assert(std::is_trivially_copyable_v<EEState>, "EEState must be snapshot-able with memcpy");

// Byte offsets for code generation. Changing any of these is an ABI change for generated code and
// for persistent JIT cache metadata; bump kEEStateLayoutVersion when it happens.
inline constexpr std::uint32_t kEEStateLayoutVersion = 1;

struct EEStateLayout {
    static constexpr std::size_t gpr = offsetof(EEState, gpr);
    static constexpr std::size_t hi = offsetof(EEState, hi);
    static constexpr std::size_t lo = offsetof(EEState, lo);
    static constexpr std::size_t sa = offsetof(EEState, sa);
    static constexpr std::size_t pc = offsetof(EEState, pc);
    static constexpr std::size_t nextPc = offsetof(EEState, nextPc);
    static constexpr std::size_t inDelaySlot = offsetof(EEState, inDelaySlot);
    static constexpr std::size_t cop0 = offsetof(EEState, cop0);
    static constexpr std::size_t fpu = offsetof(EEState, fpu);
    static constexpr std::size_t fpr = offsetof(EEState, fpu) + offsetof(FpuState, fpr);
    static constexpr std::size_t fpuAcc = offsetof(EEState, fpu) + offsetof(FpuState, acc);
    static constexpr std::size_t fcr31 = offsetof(EEState, fpu) + offsetof(FpuState, fcr31);
    static constexpr std::size_t vu0 = offsetof(EEState, vu0);
    static constexpr std::size_t vf = offsetof(EEState, vu0) + offsetof(Vu0State, vf);
    static constexpr std::size_t vuAcc = offsetof(EEState, vu0) + offsetof(Vu0State, acc);
    static constexpr std::size_t vuCcr = offsetof(EEState, vu0) + offsetof(Vu0State, ccr);
    static constexpr std::size_t retired = offsetof(EEState, retired);
    static constexpr std::size_t exitReason = offsetof(EEState, exitReason);
    static constexpr std::size_t size = sizeof(EEState);
};

// Pinned layout (version 1). 128-bit fields must stay 16-byte aligned so codegen can use aligned
// vector loads.
static_assert(EEStateLayout::gpr == 0);
static_assert(EEStateLayout::hi == 512 && EEStateLayout::lo == 528);
static_assert(EEStateLayout::sa == 544 && EEStateLayout::pc == 548);
static_assert(EEStateLayout::nextPc == 552 && EEStateLayout::inDelaySlot == 556);
static_assert(EEStateLayout::cop0 == 560 && sizeof(Cop0State) == 128 + 48 + 16 * kTlbEntries);
static_assert(EEStateLayout::fpu == 1504 && sizeof(FpuState) == 144);
static_assert(EEStateLayout::vu0 == 1648 && sizeof(Vu0State) == 656);
static_assert(EEStateLayout::vf % 16 == 0 && EEStateLayout::vuAcc % 16 == 0);
static_assert(EEStateLayout::retired == 2304 && EEStateLayout::exitReason == 2312);
static_assert(EEStateLayout::size == 2320);

// ---------------------------------------------------------------------------------------------
// Reset and diagnostics
// ---------------------------------------------------------------------------------------------

// Fixed identification values. Taken from PCSX2's cpuReset (an implementation, not a hardware
// measurement); see docs/ee-state.md, "Unverified values".
inline constexpr std::uint32_t kPRIdValue = 0x00002E20u;
inline constexpr std::uint32_t kFcr0Value = 0x00002E00u;
inline constexpr std::uint32_t kFcr31Reset = 0x01000001u;
inline constexpr std::uint32_t kStatusReset = status::CU0 | status::CU1 | status::CU2 | status::BEV | status::ERL;

// Zeroes everything, then sets the hardwired registers and the values that are defined at power-on
// (PRId, FCR0, FCR31, Status, Random). `entry` becomes pc. This models a CPU reset, not the state
// a game's ELF sees after the BIOS kernel has started it: the loader / kernel HLE sets sp, gp,
// argc/argv and the user-mode Status on top of this.
void resetPowerOn(EEState& state, std::uint32_t entry = 0xBFC00000u) noexcept;

// Register names for logs and diffs.
std::string_view gprName(unsigned index) noexcept;        // "zero".."ra"
std::string_view cop0Name(unsigned index) noexcept;       // "Status", or "cop0_7" for reserved
std::string_view vu0CtrlName(unsigned index) noexcept;    // "vi3", "Status", "Q", ... or "ccr_19"

// One difference between two states, for interpreter-vs-JIT differential tests.
struct StateDifference {
    std::string field;   // e.g. "gpr[4].ud[0] (a0)", "fpu.fpr[12]", "cop0.Status"
    std::uint64_t expected = 0;
    std::uint64_t actual = 0;
};

// Every guest-visible field that differs (padding is ignored). Empty means equal.
std::vector<StateDifference> diffStates(const EEState& expected, const EEState& actual);

// Human-readable multi-line dump of GPRs, HI/LO, SA, PC, the main COP0 registers, FPU and VU0.
std::string formatState(const EEState& state);

} // namespace p3fes::ee
