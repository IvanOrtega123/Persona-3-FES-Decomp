#include "p3fes/ee/ee_state.hpp"

#include <cstdio>
#include <string>

namespace p3fes::ee {

namespace {

constexpr std::string_view kGprNames[32] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};

constexpr std::string_view kCop0Names[32] = {
    "Index",    "Random",   "EntryLo0", "EntryLo1", "Context",  "PageMask", "Wired",   "cop0_7",
    "BadVAddr", "Count",    "EntryHi",  "Compare",  "Status",   "Cause",    "EPC",     "PRId",
    "Config",   "cop0_17",  "cop0_18",  "cop0_19",  "cop0_20",  "cop0_21",  "cop0_22", "BadPAddr",
    "Debug",    "Perf",     "cop0_26",  "cop0_27",  "TagLo",    "TagHi",    "ErrorEPC", "cop0_31"};

constexpr std::string_view kVu0CtrlNames[32] = {
    "vi0",    "vi1",    "vi2",      "vi3",    "vi4",    "vi5",    "vi6",      "vi7",
    "vi8",    "vi9",    "vi10",     "vi11",   "vi12",   "vi13",   "vi14",     "vi15",
    "Status", "MAC",    "Clipping", "ccr_19", "R",      "I",      "Q",        "ccr_23",
    "ccr_24", "ccr_25", "TPC",      "CMSAR0", "FBRST",  "VPU_STAT", "ccr_30", "CMSAR1"};

class Differ {
public:
    explicit Differ(std::vector<StateDifference>& out) : out_(out) {}

    void check(const std::string& field, std::uint64_t expected, std::uint64_t actual)
    {
        if (expected != actual) {
            out_.push_back({field, expected, actual});
        }
    }
    void check128(const std::string& field, const GuestGpr& expected, const GuestGpr& actual)
    {
        check(field + ".ud[0]", expected.ud[0], actual.ud[0]);
        check(field + ".ud[1]", expected.ud[1], actual.ud[1]);
    }
    void checkVector(const std::string& field, const GuestVector& expected, const GuestVector& actual)
    {
        static constexpr char kLane[4] = {'x', 'y', 'z', 'w'};
        for (unsigned i = 0; i < 4; ++i) {
            check(field + '.' + kLane[i], expected.f[i], actual.f[i]);
        }
    }

private:
    std::vector<StateDifference>& out_;
};

std::string hex(std::uint64_t value, int digits)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%0*llx", digits, static_cast<unsigned long long>(value));
    return buf;
}

} // namespace

void resetPowerOn(EEState& state, std::uint32_t entry) noexcept
{
    state = EEState{};
    state.pc = entry;
    state.nextPc = entry + 4u;
    state.cop0[Cop0Reg::Status] = kStatusReset;
    state.cop0[Cop0Reg::PRId] = kPRIdValue;
    state.cop0[Cop0Reg::Random] = static_cast<std::uint32_t>(kTlbEntries - 1);
    state.fpu.fcr0 = kFcr0Value;
    state.fpu.fcr31 = kFcr31Reset;
    state.vu0[Vu0Ctrl::R] = kFloatOne;  // random register: mantissa 0, exponent of 1.0
    state.enforceHardwired();
}

std::string_view gprName(unsigned index) noexcept { return kGprNames[index & 31u]; }
std::string_view cop0Name(unsigned index) noexcept { return kCop0Names[index & 31u]; }
std::string_view vu0CtrlName(unsigned index) noexcept { return kVu0CtrlNames[index & 31u]; }

std::vector<StateDifference> diffStates(const EEState& expected, const EEState& actual)
{
    std::vector<StateDifference> out;
    Differ d(out);

    for (unsigned i = 0; i < 32; ++i) {
        d.check128("gpr[" + std::to_string(i) + "] (" + std::string(gprName(i)) + ")", expected.gpr[i], actual.gpr[i]);
    }
    d.check128("hi", expected.hi, actual.hi);
    d.check128("lo", expected.lo, actual.lo);
    d.check("sa", expected.sa, actual.sa);
    d.check("pc", expected.pc, actual.pc);
    d.check("nextPc", expected.nextPc, actual.nextPc);
    d.check("inDelaySlot", expected.inDelaySlot, actual.inDelaySlot);

    const Cop0State& ec = expected.cop0;
    const Cop0State& ac = actual.cop0;
    for (unsigned i = 0; i < 32; ++i) {
        d.check("cop0." + std::string(cop0Name(i)), ec.r[i], ac.r[i]);
    }
    d.check("cop0.bpc", ec.bpc, ac.bpc);
    d.check("cop0.iab", ec.iab, ac.iab);
    d.check("cop0.iabm", ec.iabm, ac.iabm);
    d.check("cop0.dab", ec.dab, ac.dab);
    d.check("cop0.dabm", ec.dabm, ac.dabm);
    d.check("cop0.dvb", ec.dvb, ac.dvb);
    d.check("cop0.dvbm", ec.dvbm, ac.dvbm);
    d.check("cop0.pccr", ec.pccr, ac.pccr);
    d.check("cop0.pcr0", ec.pcr0, ac.pcr0);
    d.check("cop0.pcr1", ec.pcr1, ac.pcr1);
    for (std::size_t i = 0; i < kTlbEntries; ++i) {
        const std::string base = "cop0.tlb[" + std::to_string(i) + "].";
        d.check(base + "pageMask", ec.tlb[i].pageMask, ac.tlb[i].pageMask);
        d.check(base + "entryHi", ec.tlb[i].entryHi, ac.tlb[i].entryHi);
        d.check(base + "entryLo0", ec.tlb[i].entryLo0, ac.tlb[i].entryLo0);
        d.check(base + "entryLo1", ec.tlb[i].entryLo1, ac.tlb[i].entryLo1);
    }

    for (unsigned i = 0; i < 32; ++i) {
        d.check("fpu.fpr[" + std::to_string(i) + "]", expected.fpu.fpr[i], actual.fpu.fpr[i]);
    }
    d.check("fpu.acc", expected.fpu.acc, actual.fpu.acc);
    d.check("fpu.fcr0", expected.fpu.fcr0, actual.fpu.fcr0);
    d.check("fpu.fcr31", expected.fpu.fcr31, actual.fpu.fcr31);

    for (unsigned i = 0; i < 32; ++i) {
        d.checkVector("vu0.vf[" + std::to_string(i) + "]", expected.vu0.vf[i], actual.vu0.vf[i]);
    }
    d.checkVector("vu0.acc", expected.vu0.acc, actual.vu0.acc);
    for (unsigned i = 0; i < 32; ++i) {
        d.check("vu0." + std::string(vu0CtrlName(i)), expected.vu0.ccr[i], actual.vu0.ccr[i]);
    }

    d.check("retired", expected.retired, actual.retired);
    d.check("exitReason", expected.exitReason, actual.exitReason);
    return out;
}

std::string formatState(const EEState& s)
{
    std::string out;
    out += "pc=" + hex(s.pc, 8) + " nextPc=" + hex(s.nextPc, 8) + (s.inDelaySlot != 0 ? " [delay slot]" : "") +
           " sa=" + hex(s.sa, 8) + " retired=" + std::to_string(s.retired) + '\n';
    for (unsigned i = 0; i < 32; ++i) {
        std::string name(gprName(i));
        name.resize(4, ' ');
        out += name + '=' + hex(s.gpr[i].ud[1], 16) + '_' + hex(s.gpr[i].ud[0], 16) + ((i & 1u) != 0 ? "\n" : "  ");
    }
    out += "hi  =" + hex(s.hi.ud[1], 16) + '_' + hex(s.hi.ud[0], 16) + "  lo  =" + hex(s.lo.ud[1], 16) + '_' +
           hex(s.lo.ud[0], 16) + '\n';
    out += "Status=" + hex(s.cop0[Cop0Reg::Status], 8) + " Cause=" + hex(s.cop0[Cop0Reg::Cause], 8) +
           " EPC=" + hex(s.cop0[Cop0Reg::EPC], 8) + " Count=" + hex(s.cop0[Cop0Reg::Count], 8) +
           " Compare=" + hex(s.cop0[Cop0Reg::Compare], 8) + " BadVAddr=" + hex(s.cop0[Cop0Reg::BadVAddr], 8) + '\n';
    for (unsigned i = 0; i < 32; ++i) {
        out += "f" + std::to_string(i) + (i < 10 ? " " : "") + '=' + hex(s.fpu.fpr[i], 8) + ((i & 7u) == 7u ? "\n" : " ");
    }
    out += "fpu.acc=" + hex(s.fpu.acc, 8) + " fcr31=" + hex(s.fpu.fcr31, 8) + '\n';
    for (unsigned i = 0; i < 32; ++i) {
        const GuestVector& v = s.vu0.vf[i];
        out += "vf" + std::to_string(i) + (i < 10 ? " " : "") + '=' + hex(v.f[0], 8) + ' ' + hex(v.f[1], 8) + ' ' +
               hex(v.f[2], 8) + ' ' + hex(v.f[3], 8) + ((i & 1u) != 0 ? "\n" : "  ");
    }
    out += "vu.acc=" + hex(s.vu0.acc.f[0], 8) + ' ' + hex(s.vu0.acc.f[1], 8) + ' ' + hex(s.vu0.acc.f[2], 8) + ' ' +
           hex(s.vu0.acc.f[3], 8) + '\n';
    for (unsigned i = 0; i < 16; ++i) {
        out += "vi" + std::to_string(i) + '=' + hex(s.vu0.ccr[i], 4) + ((i & 7u) == 7u ? "\n" : " ");
    }
    out += "Q=" + hex(s.vu0[Vu0Ctrl::Q], 8) + " I=" + hex(s.vu0[Vu0Ctrl::I], 8) + " R=" + hex(s.vu0[Vu0Ctrl::R], 8) +
           " Status=" + hex(s.vu0[Vu0Ctrl::Status], 8) + " MAC=" + hex(s.vu0[Vu0Ctrl::MAC], 8) +
           " Clip=" + hex(s.vu0[Vu0Ctrl::Clipping], 8) + '\n';
    return out;
}

} // namespace p3fes::ee
