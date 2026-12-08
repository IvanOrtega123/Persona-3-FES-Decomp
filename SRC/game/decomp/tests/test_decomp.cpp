// Readable game code and the shadow verifier (docs/native-game-code.md).
//
// Without game data: the guest-call bridge and the verifier on hand-assembled code, and the
// calendar and flag functions on synthetic tables.
// With P3FES_MAIN_ELF set to the European main.elf (SLES-55354): a differential test that runs
// each side-effect-free rewritten function and its original MIPS code on the reference
// interpreter for many inputs and compares the results.
#include "support/test_framework.hpp"

#include "p3fes/game/decomp/dat_calendar.hpp"
#include "p3fes/game/decomp/g_data.hpp"
#include "p3fes/hle/native_functions.hpp"
#include "p3fes/interp/interpreter.hpp"
#include "p3fes/runtime/elf_loader.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

using namespace p3fes;
using namespace p3fes::game::decomp;

namespace {

constexpr std::uint32_t kAddiuV0A0_1 = 0x24820001; // addiu v0, a0, 1
constexpr std::uint32_t kSwA0_0_A1 = 0xACA40000;   // sw    a0, 0(a1)
constexpr std::uint32_t kJrRa = 0x03E00008;        // jr    ra
constexpr std::uint32_t kNop = 0;
constexpr std::uint32_t kSyscall = 0x0000000C;     // syscall

// Runs guest code on the reference interpreter until `ret`; refuses kernel calls.
std::string runToReturn(ee::EEState& s, runtime::GuestMemory& m, std::uint32_t ret, std::uint64_t limit = 1'000'000)
{
    interp::Interpreter in(s, m);
    for (std::uint64_t i = 0; i < limit; ++i) {
        if (s.pc == ret && s.inDelaySlot == 0) return {};
        const auto r = in.step();
        if (!r.ok()) return std::string("stopped: ") + r.detail;
    }
    return "instruction limit";
}

// A minimal executor: Verify's reference runs and native guest calls on the interpreter, with
// FunctionHooks consulted at each instruction (as p3fes-run does).
struct MiniExecutor {
    runtime::GuestMemory& mem;
    hle::FunctionHooks& hooks;
    std::string operator()(ee::EEState& s, std::uint32_t ret, hle::GuestRunKind) const
    {
        interp::Interpreter in(s, mem);
        for (int i = 0; i < 1'000'000; ++i) {
            if (s.pc == ret && s.inDelaySlot == 0) return {};
            hle::HookOutcome o;
            if (hooks.run(s, mem, o) != nullptr) {
                if (o.action == hle::HookOutcome::Action::Return || o.action == hle::HookOutcome::Action::Resumed) continue;
                if (o.action == hle::HookOutcome::Action::Stop) return o.detail;
            }
            const auto r = in.step();
            if (!r.ok()) return std::string("stopped: ") + r.detail;
        }
        return "instruction limit";
    }
};

void put(runtime::GuestMemory& m, std::uint32_t at, std::initializer_list<std::uint32_t> words)
{
    for (const auto w : words) {
        m.store32(at, w);
        at += 4;
    }
}

ee::EEState callState(std::uint32_t entry, std::uint32_t a0, std::uint32_t a1 = 0)
{
    ee::EEState s{};
    s.pc = entry;
    s.nextPc = entry + 4;
    // Arguments arrive sign-extended to 64 bits, as the MIPS ABI passes 32-bit values.
    s.r(4).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(a0))));
    s.r(5).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(a1))));
    s.r(29).setU64(0, 0x01F00000); // $sp
    s.r(31).setU64(0, 0x00300000); // $ra
    return s;
}

// The calendar tables at test addresses, filled like the European executable's.
GameAddresses syntheticTables(runtime::GuestMemory& m)
{
    GameAddresses a;
    a.globalWork = 0x00400000;
    a.numOfDaysInMonths = 0x00420000;
    a.holidays = 0x00430000;
    const std::int16_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    for (int i = 0; i < 12; ++i) m.store16(a.numOfDaysInMonths + 2 * i, static_cast<std::uint16_t>(days[i]));
    const std::int16_t holidays[][2] = {{4, 29}, {5, 4}, {1, 1}, {-1, -1}};
    for (int i = 0; i < 4; ++i) {
        m.store16(a.holidays + 4 * i, static_cast<std::uint16_t>(holidays[i][0]));
        m.store16(a.holidays + 4 * i + 2, static_cast<std::uint16_t>(holidays[i][1]));
    }
    return a;
}

} // namespace

TEST_CASE("decomp: Guest::call runs a guest function and restores pc and ra")
{
    runtime::GuestMemory mem;
    put(mem, 0x00200000, {kAddiuV0A0_1, kJrRa, kNop});
    ee::EEState s = callState(0x00100000, 0);
    hle::Guest g(s, mem, [&](ee::EEState& st, std::uint32_t ret) { return runToReturn(st, mem, ret); });
    CHECK_EQ(g.call(0x00200000, {41}), 42u);
    CHECK_EQ(s.pc, 0x00100000u);
    CHECK_EQ(s.r(31).u32(0), 0x00300000u);
}

TEST_CASE("decomp: a failing guest call throws GuestCallFailed")
{
    runtime::GuestMemory mem;
    put(mem, 0x00200000, {kSyscall, kJrRa, kNop});
    ee::EEState s = callState(0x00100000, 0);
    hle::Guest g(s, mem, [&](ee::EEState& st, std::uint32_t ret) { return runToReturn(st, mem, ret); });
    bool threw = false;
    try {
        g.call(0x00200000);
    } catch (const hle::GuestCallFailed&) {
        threw = true;
    }
    CHECK(threw);
}

TEST_CASE("decomp: verify mode keeps the original result and counts agreement")
{
    runtime::GuestMemory mem;
    hle::FunctionHooks hooks;
    put(mem, 0x00200000, {kAddiuV0A0_1, kJrRa, kNop});
    hle::NativeFunctions fns(hle::NativeMode::Verify, {}, MiniExecutor{mem, hooks});
    fns.add({0x00200000, "plusOne", true, [](hle::Guest& g) { g.ret(g.arg<std::uint32_t>(0) + 1); }});
    fns.bind(hooks);

    ee::EEState s = callState(0x00200000, 7);
    hle::HookOutcome o;
    CHECK(hooks.run(s, mem, o) != nullptr);
    CHECK(o.action == hle::HookOutcome::Action::Resumed);
    CHECK_EQ(s.pc, 0x00300000u);
    CHECK_EQ(s.r(2).u32(0), 8u);
    CHECK_EQ(s.retired, 3u); // the original's time: addiu, jr and the delay slot
    CHECK_EQ(fns.stats(0x00200000)->verified, 1u);
    CHECK_EQ(fns.stats(0x00200000)->mismatches, 0u);
}

TEST_CASE("decomp: verify mode reports a wrong result and a wrong memory write")
{
    runtime::GuestMemory mem;
    hle::FunctionHooks hooks;
    put(mem, 0x00200000, {kSwA0_0_A1, kJrRa, kAddiuV0A0_1});
    hle::NativeFunctions fns(hle::NativeMode::Verify, {}, MiniExecutor{mem, hooks});
    fns.add({0x00200000, "storeAndPlusOne", true, [](hle::Guest& g) {
                 g.store<std::uint32_t>(g.arg<std::uint32_t>(1), g.arg<std::uint32_t>(0) + 100); // wrong value
                 g.ret(g.arg<std::uint32_t>(0) + 2);                                            // wrong result
             }});
    fns.bind(hooks);

    ee::EEState s = callState(0x00200000, 5, 0x00500000);
    hle::HookOutcome o;
    hooks.run(s, mem, o);
    CHECK(o.action == hle::HookOutcome::Action::Resumed);
    CHECK_EQ(s.r(2).u32(0), 6u);                // the original's result is kept
    CHECK_EQ(mem.load32(0x00500000), 5u);        // and its memory
    CHECK_EQ(fns.stats(0x00200000)->mismatches, 1u);
    const auto& first = fns.stats(0x00200000)->firstMismatch;
    CHECK(first.find("v0") != std::string::npos);
    CHECK(first.find("RAM bytes differ, first at 0x00500000") != std::string::npos);
}

TEST_CASE("decomp: native mode replaces the original")
{
    runtime::GuestMemory mem;
    hle::FunctionHooks hooks;
    put(mem, 0x00200000, {kSyscall, kJrRa, kNop}); // would stop if it ran
    hle::NativeFunctions fns(hle::NativeMode::Native, {}, MiniExecutor{mem, hooks});
    fns.add({0x00200000, "plusOne", true, [](hle::Guest& g) { g.ret(g.arg<std::uint32_t>(0) + 1); }});
    fns.bind(hooks);
    ee::EEState s = callState(0x00200000, 1);
    hle::HookOutcome o;
    hooks.run(s, mem, o);
    CHECK(o.action == hle::HookOutcome::Action::Return);
    CHECK_EQ(s.r(2).u32(0), 2u);
    CHECK_EQ(s.pc, 0x00300000u);
}

TEST_CASE("decomp: calendar arithmetic on the game's month table")
{
    runtime::GuestMemory mem;
    const GameAddresses at = syntheticTables(mem);
    ee::EEState s{};
    hle::Guest g(s, mem, {});
    GameContext ctx(g, at);

    CHECK_EQ(clndGetMonthFromDaysSinceApr5(ctx, 0), 4);       // April 5
    CHECK_EQ(clndGetDayOfMonthFromDaysSinceApr5(ctx, 0), 5);
    CHECK_EQ(clndGetMonthFromDaysSinceApr5(ctx, 26), 5);      // May 1
    CHECK_EQ(clndGetDayOfMonthFromDaysSinceApr5(ctx, 26), 1);
    CHECK_EQ(clndGetMonthFromDaysSinceApr5(ctx, 271), 1);     // January 1 of the next year
    CHECK_EQ(clndGetDayOfMonthFromDaysSinceApr5(ctx, 271), 1);
    CHECK_EQ(clndGetDaysSinceStartFromDate(ctx, 1, 1), 271);
    CHECK_EQ(clndGetDaysSinceStartFromDate(ctx, 4, 5), 0);
    CHECK_EQ(clndGetWeekDay(ctx, 0), CALENDAR_DAY_SUNDAY);
    CHECK_EQ(clndGetWeekDay(ctx, -1), CALENDAR_DAY_SATURDAY);

    datSetTime(ctx, 3);
    CHECK_EQ(datGetTime(ctx), 3);
    calendarWork(ctx).daysSinceApr5 = 24; // April 29: listed, a Wednesday (day 0 is a Sunday)
    CHECK_EQ(clndGetCurrentMonth(ctx), 4);
    CHECK_EQ(clndGetCurrentDay(ctx), 29);
    CHECK_EQ(clndGetCurrentWeekDay(ctx), static_cast<u32>(CALENDAR_DAY_WEDNESDAY));
    CHECK_EQ(clndIsHolidayOrSunday(ctx), 1);
    calendarWork(ctx).daysSinceApr5 = 25; // April 30, a Thursday, not listed
    CHECK_EQ(clndIsHolidayOrSunday(ctx), 0);
    calendarWork(ctx).daysSinceApr5 = 28; // May 3, a Sunday
    CHECK_EQ(clndIsHolidayOrSunday(ctx), 1);
    calendarWork(ctx).daysSinceApr5 = 29; // May 4, a Monday, listed
    CHECK_EQ(clndIsHolidayOrSunday(ctx), 1);
}

TEST_CASE("decomp: event flags")
{
    runtime::GuestMemory mem;
    const GameAddresses at = syntheticTables(mem);
    ee::EEState s{};
    hle::Guest g(s, mem, {});
    GameContext ctx(g, at);
    CHECK_EQ(datGetFlag(ctx, 2575), 0u);
    datSetFlag(ctx, 2575, 1);
    CHECK_EQ(datGetFlag(ctx, 2575), 1u);
    CHECK_EQ(mem.load32(at.globalWork + global_work::flags + 80 * 4), 1u << 15);
    datSetFlag(ctx, 2575, 0);
    CHECK_EQ(datGetFlag(ctx, 2575), 0u);
}

// --- Differential test against the European executable (needs P3FES_MAIN_ELF) ----------------

namespace {

struct ElfFixture {
    runtime::GuestMemory mem;
    bool loaded = false;
    ElfFixture()
    {
        const char* path = std::getenv("P3FES_MAIN_ELF");
        if (path == nullptr || !std::filesystem::exists(path)) return;
        runtime::loadElfFile(mem, path);
        loaded = true;
    }
};

struct Sles55354 {
    GameAddresses at;
    Sles55354()
    {
        at.globalWork = 0x00838580u;
        at.partyPcs = 0x00836390u;
        at.playerExpThreshold = 0x005DE2D0u;
        at.numOfDaysInMonths = 0x005E5DE0u;
        at.holidays = 0x005E5CC0u;
    }
};

// The guest data the compared functions read and write: gPcs and gGlobalWork. The
// tables they only read (months, holidays) lie outside it and are never written.
constexpr std::uint32_t kWindowBegin = 0x00836000u, kWindowEnd = 0x00842000u; // gPcs .. gGlobalWork
int gCompared = 0; // calls where both sides ran to the end

// Runs the original at `entry` and the C++ on the same starting memory; compares $v0 and the
// data window. Returns the number of differences (0 when the original could not run to its end).
template <typename Native>
int compareOne(runtime::GuestMemory& mem, const GameAddresses& at, std::uint32_t entry, std::uint32_t a0,
               std::uint32_t a1, bool returnsValue, Native native)
{
    std::uint8_t* window = mem.rdram().data() + kWindowBegin;
    const std::size_t size = kWindowEnd - kWindowBegin;
    const std::vector<std::uint8_t> before(window, window + size);
    ee::EEState o = callState(entry, a0, a1);
    if (!runToReturn(o, mem, 0x00300000).empty()) {
        std::memcpy(window, before.data(), size);
        if (std::getenv("P3FES_DECOMP_TRACE")) std::fprintf(stderr, "skipped %08x a0=%08x\n", entry, a0);
        return 0; // not comparable (e.g. a kernel call on an error path)
    }
    const std::vector<std::uint8_t> original(window, window + size);
    std::memcpy(window, before.data(), size);
    ++gCompared;

    ee::EEState n = callState(entry, a0, a1);
    hle::Guest g(n, mem, {});
    GameContext ctx(g, at);
    native(ctx, g);
    int bad = 0;
    if (returnsValue && n.r(2).u64(0) != o.r(2).u64(0)) ++bad;
    if (std::memcmp(window, original.data(), size) != 0) ++bad;
    std::memcpy(window, before.data(), size);
    return bad;
}

} // namespace

TEST_CASE("decomp: rewritten functions equal the SLES-55354 originals (P3FES_MAIN_ELF)")
{
    static ElfFixture elf;
    if (!elf.loaded) return; // no game data on this machine: nothing to compare against
    const Sles55354 eu;
    auto& mem = elf.mem;
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> day(-40, 400), wide(-70000, 70000), month(1, 12), mday(1, 31);
    int failures = 0;

    for (int i = 0; i < 2000; ++i) {
        const std::int32_t d = (i % 4 == 0) ? wide(rng) : day(rng);
        failures += compareOne(mem, eu.at, 0x0017EF60, static_cast<std::uint32_t>(d), 0, true,
                               [d](GameContext& c, hle::Guest& g) { g.ret(clndGetMonthFromDaysSinceApr5(c, d)); });
        failures += compareOne(mem, eu.at, 0x0017F0F0, static_cast<std::uint32_t>(d), 0, true,
                               [d](GameContext& c, hle::Guest& g) { g.ret(clndGetDayOfMonthFromDaysSinceApr5(c, d)); });
        failures += compareOne(mem, eu.at, 0x0017F210, static_cast<std::uint32_t>(d), 0, true,
                               [d](GameContext& c, hle::Guest& g) { g.ret(clndGetWeekDay(c, d)); });
        const std::int32_t mo = month(rng), md = mday(rng);
        failures += compareOne(mem, eu.at, 0x0017EFE0, static_cast<std::uint32_t>(mo), static_cast<std::uint32_t>(md), true,
                               [mo, md](GameContext& c, hle::Guest& g) { g.ret(clndGetDaysSinceStartFromDate(c, mo, md)); });

        // Functions of the current date: set it first (in guest memory, before both runs).
        mem.store16(eu.at.globalWork + global_work::calendarWork, static_cast<std::uint16_t>(static_cast<std::int16_t>(d)));
        failures += compareOne(mem, eu.at, 0x0017F050, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetCurrentMonth(c)); });
        failures += compareOne(mem, eu.at, 0x0017F170, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetCurrentDay(c)); });
        failures += compareOne(mem, eu.at, 0x0017F230, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetCurrentWeekDay(c)); });
        failures += compareOne(mem, eu.at, 0x0017F420, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(clndIsHolidayOrSunday(c)); });
        failures += compareOne(mem, eu.at, 0x00170650, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetDaysSinceApr5(c)); });

        // Flags (in range and not 4982, whose debug print needs the kernel).
        const std::int32_t bit = static_cast<std::int32_t>(rng() % FLG_MAX);
        if (bit == 4982) continue;
        const std::uint32_t on = rng() & 1u;
        failures += compareOne(mem, eu.at, 0x00170920, static_cast<std::uint32_t>(bit), on, false,
                               [bit, on](GameContext& c, hle::Guest&) { datSetFlag(c, bit, on); });
        mem.store32(eu.at.globalWork + global_work::flags + static_cast<std::uint32_t>(bit / 32) * 4, static_cast<std::uint32_t>(rng()));
        failures += compareOne(mem, eu.at, 0x001708C0, static_cast<std::uint32_t>(bit), 0, true,
                               [bit](GameContext& c, hle::Guest& g) { g.ret(datGetFlag(c, bit)); });
        const std::uint32_t v = static_cast<std::uint32_t>(rng());
        failures += compareOne(mem, eu.at, 0x00170880, v, 0, false, [v](GameContext& c, hle::Guest&) { datSetTime(c, static_cast<u8>(v)); });
        failures += compareOne(mem, eu.at, 0x00170890, v, 0, false,
                               [v](GameContext& c, hle::Guest&) { datSetDaysSkipTarget(c, static_cast<s16>(v)); });
        failures += compareOne(mem, eu.at, 0x001708A0, v, 0, false,
                               [v](GameContext& c, hle::Guest&) { datSetTimeSkipTarget(c, static_cast<u8>(v)); });
        failures += compareOne(mem, eu.at, 0x001708B0, v, 0, false, [v](GameContext& c, hle::Guest&) { datSetSkipToTarget(c, v); });
        mem.store32(eu.at.globalWork + global_work::calendarWork + 4, v);
        failures += compareOne(mem, eu.at, 0x00170660, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetTime(c)); });
        failures += compareOne(mem, eu.at, 0x00170690, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetSkipToTarget(c)); });
        failures += compareOne(mem, eu.at, 0x00170670, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetDaysSkipTarget(c)); });
        failures += compareOne(mem, eu.at, 0x00170680, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetTimeSkipTarget(c)); });
    }
    CHECK_EQ(failures, 0);
    CHECK(gCompared > 30000); // 20 functions, 2000 rounds: nearly every call is comparable
}

TEST_CASE("decomp: rewritten character, money and party data equal the SLES-55354 originals (P3FES_MAIN_ELF)")
{
    static ElfFixture elf;
    if (!elf.loaded) return;
    const Sles55354 eu;
    auto& mem = elf.mem;
    std::mt19937 rng(777);
    const auto u = [](auto v) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(v)); };
    const int before = gCompared;
    int failures = 0;

    for (int i = 0; i < 1000; ++i) {
        // Random party records and hero fields (gPcs and the start of gGlobalWork).
        for (std::uint32_t a = eu.at.partyPcs; a < eu.at.globalWork + 0x1000; a += 4) mem.store32(a, static_cast<std::uint32_t>(rng()));
        for (std::uint32_t k = 0; k < 4; ++k) mem.store32(eu.at.globalWork + global_work::heroMoney + 4 * k, static_cast<std::uint32_t>(rng()));
        mem.store16(eu.at.globalWork + global_work::equippedPersona, static_cast<std::uint16_t>(rng() % 12));
        const s16 pc = static_cast<s16>(1 + rng() % 10); // 1 = hero, 2..10 = party members
        const s16 value = static_cast<s16>(rng());

        failures += compareOne(mem, eu.at, 0x0016DE20, u(pc), 0, true, [pc](GameContext& c, hle::Guest& g) { g.ret(datGetAcademicPoint(c, pc)); });
        failures += compareOne(mem, eu.at, 0x0016DE70, u(pc), 0, true, [pc](GameContext& c, hle::Guest& g) { g.ret(datGetCharmPoint(c, pc)); });
        failures += compareOne(mem, eu.at, 0x0016DEC0, u(pc), 0, true, [pc](GameContext& c, hle::Guest& g) { g.ret(datGetCouragePoint(c, pc)); });
        failures += compareOne(mem, eu.at, 0x0016DF90, u(pc), 0, true, [pc](GameContext& c, hle::Guest& g) { g.ret(datGetPersonaId(c, pc)); });
        failures += compareOne(mem, eu.at, 0x0016E040, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetEquippedPersona(c)); });
        failures += compareOne(mem, eu.at, 0x0016E490, u(pc), 0, true, [pc](GameContext& c, hle::Guest& g) { g.ret(datGetUnit(c, pc)); });
        failures += compareOne(mem, eu.at, 0x0016E520, u(pc), 0, false, [pc](GameContext& c, hle::Guest&) { datInitUnit(c, pc); });
        failures += compareOne(mem, eu.at, 0x0016E620, u(PC_HERO), u(value & 0xFF), false,
                               [value](GameContext& c, hle::Guest&) { datSetLevel(c, PC_HERO, static_cast<u8>(value)); });
        failures += compareOne(mem, eu.at, 0x0016E670, u(pc), u(value), false, [pc, value](GameContext& c, hle::Guest&) { datSetHp(c, pc, value); });
        failures += compareOne(mem, eu.at, 0x0016E6C0, u(pc), u(value), false, [pc, value](GameContext& c, hle::Guest&) { datSetSp(c, pc, value); });
        const std::uint32_t exp = static_cast<std::uint32_t>(rng());
        failures += compareOne(mem, eu.at, 0x0016E960, u(PC_HERO), exp, false, [exp](GameContext& c, hle::Guest&) { datSetExp(c, PC_HERO, exp); });
        const s32 e = (i % 3 == 0) ? static_cast<s32>(rng()) : static_cast<s32>(rng() % 3000000);
        failures += compareOne(mem, eu.at, 0x0016E9B0, u(e), 0, true, [e](GameContext& c, hle::Guest& g) { g.ret(datLevelFromExp(c, e)); });
        failures += compareOne(mem, eu.at, 0x0016F4B0, u(pc), 0, true, [pc](GameContext& c, hle::Guest& g) { g.ret(datGetAiTactic(c, pc)); });

        const s16 link = static_cast<s16>(rng() % 32);
        failures += compareOne(mem, eu.at, 0x0016F2D0, u(link), 0, true, [link](GameContext& c, hle::Guest& g) { g.ret(datGetSocialLinkLevel(c, link)); });
        failures += compareOne(mem, eu.at, 0x0016F470, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetActiveSocialLink(c)); });
        failures += compareOne(mem, eu.at, 0x00170050, u(value), 0, false, [value](GameContext& c, hle::Guest&) { datSetActiveSocialLink(c, value); });

        failures += compareOne(mem, eu.at, 0x0016F480, 0, 0, true, [](GameContext& c, hle::Guest& g) { g.ret(datGetMoney(c)); });
        const std::uint32_t money = static_cast<std::uint32_t>(rng() % 10000000);
        failures += compareOne(mem, eu.at, 0x00170060, money, 0, false, [money](GameContext& c, hle::Guest&) { datSetMoney(c, money); });
        const s32 amount = (i % 2 == 0) ? static_cast<s32>(rng()) : static_cast<s32>(rng() % 20000001) - 10000000;
        failures += compareOne(mem, eu.at, 0x001700E0, u(amount), 0, true, [amount](GameContext& c, hle::Guest& g) { g.ret(datAddMoney(c, amount)); });

        const s32 slot = static_cast<s32>(rng() % 4);
        failures += compareOne(mem, eu.at, 0x0016F490, u(slot), 0, true, [slot](GameContext& c, hle::Guest& g) { g.ret(datGetPartyId(c, slot)); });
        failures += compareOne(mem, eu.at, 0x001700C0, u(slot), u(pc), false, [slot, pc](GameContext& c, hle::Guest&) { datSetPartyId(c, slot, pc); });

        const s32 aux = static_cast<s32>(rng() % 128);
        const s32 auxValue = static_cast<s32>(rng());
        failures += compareOne(mem, eu.at, 0x00170AB0, u(aux), 0, true, [aux](GameContext& c, hle::Guest& g) { g.ret(datGetAuxData(c, aux)); });
        failures += compareOne(mem, eu.at, 0x00170B10, u(aux), u(auxValue), false,
                               [aux, auxValue](GameContext& c, hle::Guest&) { datSetAuxData(c, aux, auxValue); });
        if (i % 50 == 0) {
            for (std::uint32_t k = 0; k < 128; ++k) mem.store32(eu.at.globalWork + global_work::auxData + 4 * k, static_cast<std::uint32_t>(rng()));
            for (std::uint32_t k = 0; k < FLG_MAX / 32; ++k) mem.store32(eu.at.globalWork + global_work::flags + 4 * k, static_cast<std::uint32_t>(rng()));
            failures += compareOne(mem, eu.at, 0x00170B80, 0, 0, false, [](GameContext& c, hle::Guest&) { datClearAuxData(c); });
            failures += compareOne(mem, eu.at, 0x00170A10, 0, 0, false, [](GameContext& c, hle::Guest&) { datClearFlagAll(c); });
        }
    }
    CHECK_EQ(failures, 0);
    CHECK_EQ(gCompared - before, 1000 * 23 + 20 * 2); // 23 per round plus the clears: every call is comparable
}
