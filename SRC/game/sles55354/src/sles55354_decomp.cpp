// SLES-55354 (Europe) bindings for the readable C++ game code (docs/native-game-code.md).
//
// Entry addresses come from config/symbol_addrs_sles55354.txt (USA -> Europe function map); data
// addresses were read from the European code that uses them (disassembly cited per line). The
// shadow verifier (p3fes-run --decomp verify) checks each function against the original.
#include "p3fes/game/sles55354_decomp.hpp"

#include "p3fes/game/decomp/dat_calendar.hpp"
#include "p3fes/game/decomp/g_data.hpp"

namespace p3fes::game::sles55354 {

using namespace decomp;

const GameAddresses& decompAddresses()
{
    static const GameAddresses a = [] {
        GameAddresses x;
        // gGlobalWork (USA 0x00836200 + 0x2380). Members seen at: flags +0x401C (datGetFlag
        // 0x001708C0: lui 0x84 / addiu -0x3A64), calendarWork +0x59C (datGetDaysSinceApr5
        // 0x00170650), base itself (datClearFlagAll 0x00170A14: addiu -0x7A80), heroUnit +0x24
        // (datGetUnit 0x0016E4B4), social stats +0x60/62/64 (0x0016DE38/88/D8), exp +0x68
        // (datSetExp 0x0016E980), activeSocialLink +0x74 (0x0016F474), socialLinkStat +0x76
        // (0x0016F2DC), equippedPersona +0x9A8 and personas +0x9AC (datGetPersonaId 0x0016DFB4,
        // 0x0016DFF0), auxData +0x42DC (0x00170AE8), money +0x44DC (0x0016F484), partyIds
        // +0x44E0 (0x0016F498).
        x.globalWork = 0x00838580u;
        x.partyPcs = 0x00836390u;          // datGetUnit 0x0016E4F8: lui 0x83 / addiu 0x6390 (DatPc of pc 2)
        x.playerExpThreshold = 0x005DE2D0u; // datLevelFromExp 0x0016E9B8: lui 0x5E / addiu -0x1D30
        x.numOfDaysInMonths = 0x005E5DE0u; // clndGetMonthFromDaysSinceApr5 0x0017EF74: lui 0x5E / addiu 0x5DE0
        x.holidays = 0x005E5CC0u;          // clndIsHolidayOrSunday 0x0017F498: lui 0x5E / addiu 0x5CC0
        x.gDataSourceFile = 0x005E5318u; // datSetFlag 0x0017094C: a0 for K_Assert
        x.hitString = 0x007CE328u;         // datSetFlag 0x0017096C: gp - 0x6CC8, gp = 0x007D4FF0 (crt0 0x001001C0)
        x.kAssert = 0x0019EB60u;           // K_Assert
        x.printf = 0x005247E8u;            // printf
        x.calendarDayChangedA = 0x00173FC0u; // FUN_00172890 (USA), called from 0x00170748
        x.calendarDayChangedB = 0x00174540u; // FUN_00172e10 (USA), called from 0x00170750
        return x;
    }();
    return a;
}

namespace {

// Adapts a readable function to the guest calling convention: arguments from $a0..., result to $v0.
template <typename Body>
void add(hle::NativeFunctions& fns, std::uint32_t address, const char* name, bool returnsValue, Body body)
{
    fns.add({address, name, returnsValue, [body](hle::Guest& g) {
                 GameContext ctx(g, decompAddresses());
                 body(ctx, g);
             }});
}

} // namespace

void addDecompFunctions(hle::NativeFunctions& fns)
{
    // g_data.c
    add(fns, 0x00170650, "datGetDaysSinceApr5", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetDaysSinceApr5(c)); });
    add(fns, 0x00170660, "datGetTime", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetTime(c)); });
    add(fns, 0x00170670, "datGetDaysSkipTarget", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetDaysSkipTarget(c)); });
    add(fns, 0x00170680, "datGetTimeSkipTarget", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetTimeSkipTarget(c)); });
    add(fns, 0x00170690, "datGetSkipToTarget", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetSkipToTarget(c)); });
    add(fns, 0x001706A0, "datSetDaysSinceApr5", false,
        [](GameContext& c, hle::Guest& g) { datSetDaysSinceApr5(c, g.arg<s16>(0)); });
    add(fns, 0x00170880, "datSetTime", false, [](GameContext& c, hle::Guest& g) { datSetTime(c, g.arg<u8>(0)); });
    add(fns, 0x00170890, "datSetDaysSkipTarget", false,
        [](GameContext& c, hle::Guest& g) { datSetDaysSkipTarget(c, g.arg<s16>(0)); });
    add(fns, 0x001708A0, "datSetTimeSkipTarget", false,
        [](GameContext& c, hle::Guest& g) { datSetTimeSkipTarget(c, g.arg<u8>(0)); });
    add(fns, 0x001708B0, "datSetSkipToTarget", false,
        [](GameContext& c, hle::Guest& g) { datSetSkipToTarget(c, g.arg<u32>(0)); });
    add(fns, 0x001708C0, "datGetFlag", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetFlag(c, g.arg<s32>(0))); });
    add(fns, 0x00170920, "datSetFlag", false,
        [](GameContext& c, hle::Guest& g) { datSetFlag(c, g.arg<s32>(0), g.arg<u32>(1)); });

    add(fns, 0x00170A10, "datClearFlagAll", false, [](GameContext& c, hle::Guest&) { datClearFlagAll(c); });
    add(fns, 0x0016DE20, "datGetAcademicPoint", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetAcademicPoint(c, g.arg<s16>(0))); });
    add(fns, 0x0016DE70, "datGetCharmPoint", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetCharmPoint(c, g.arg<s16>(0))); });
    add(fns, 0x0016DEC0, "datGetCouragePoint", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetCouragePoint(c, g.arg<s16>(0))); });
    add(fns, 0x0016DF90, "datGetPersonaId", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetPersonaId(c, g.arg<s16>(0))); });
    add(fns, 0x0016E040, "datGetEquippedPersona", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetEquippedPersona(c)); });
    add(fns, 0x0016E490, "datGetUnit", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetUnit(c, g.arg<s16>(0))); });
    add(fns, 0x0016E520, "datInitUnit", false, [](GameContext& c, hle::Guest& g) { datInitUnit(c, g.arg<s16>(0)); });
    add(fns, 0x0016E620, "datSetLevel", false, [](GameContext& c, hle::Guest& g) { datSetLevel(c, g.arg<s16>(0), g.arg<u8>(1)); });
    add(fns, 0x0016E670, "datSetHp", false, [](GameContext& c, hle::Guest& g) { datSetHp(c, g.arg<s16>(0), g.arg<s16>(1)); });
    add(fns, 0x0016E6C0, "datSetSp", false, [](GameContext& c, hle::Guest& g) { datSetSp(c, g.arg<s16>(0), g.arg<s16>(1)); });
    add(fns, 0x0016E960, "datSetExp", false, [](GameContext& c, hle::Guest& g) { datSetExp(c, g.arg<s16>(0), g.arg<u32>(1)); });
    add(fns, 0x0016E9B0, "datLevelFromExp", true, [](GameContext& c, hle::Guest& g) { g.ret(datLevelFromExp(c, g.arg<s32>(0))); });
    add(fns, 0x0016F4B0, "datGetAiTactic", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetAiTactic(c, g.arg<s16>(0))); });
    add(fns, 0x0016F2D0, "datGetSocialLinkLevel", true,
        [](GameContext& c, hle::Guest& g) { g.ret(datGetSocialLinkLevel(c, g.arg<s16>(0))); });
    add(fns, 0x0016F470, "datGetActiveSocialLink", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetActiveSocialLink(c)); });
    add(fns, 0x00170050, "datSetActiveSocialLink", false,
        [](GameContext& c, hle::Guest& g) { datSetActiveSocialLink(c, g.arg<s16>(0)); });
    add(fns, 0x0016F480, "datGetMoney", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetMoney(c)); });
    add(fns, 0x00170060, "datSetMoney", false, [](GameContext& c, hle::Guest& g) { datSetMoney(c, g.arg<u32>(0)); });
    add(fns, 0x001700E0, "datAddMoney", true, [](GameContext& c, hle::Guest& g) { g.ret(datAddMoney(c, g.arg<s32>(0))); });
    add(fns, 0x0016F490, "datGetPartyId", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetPartyId(c, g.arg<s32>(0))); });
    add(fns, 0x001700C0, "datSetPartyId", false,
        [](GameContext& c, hle::Guest& g) { datSetPartyId(c, g.arg<s32>(0), g.arg<s16>(1)); });
    add(fns, 0x00170AB0, "datGetAuxData", true, [](GameContext& c, hle::Guest& g) { g.ret(datGetAuxData(c, g.arg<s32>(0))); });
    add(fns, 0x00170B10, "datSetAuxData", false,
        [](GameContext& c, hle::Guest& g) { datSetAuxData(c, g.arg<s32>(0), g.arg<s32>(1)); });
    add(fns, 0x00170B80, "datClearAuxData", false, [](GameContext& c, hle::Guest&) { datClearAuxData(c); });

    // datCalendar.c
    add(fns, 0x0017EF60, "clndGetMonthFromDaysSinceApr5", true,
        [](GameContext& c, hle::Guest& g) { g.ret(clndGetMonthFromDaysSinceApr5(c, g.arg<s32>(0))); });
    add(fns, 0x0017EFE0, "clndGetDaysSinceStartFromDate", true,
        [](GameContext& c, hle::Guest& g) { g.ret(clndGetDaysSinceStartFromDate(c, g.arg<s32>(0), g.arg<s32>(1))); });
    add(fns, 0x0017F050, "clndGetCurrentMonth", true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetCurrentMonth(c)); });
    add(fns, 0x0017F0F0, "clndGetDayOfMonthFromDaysSinceApr5", true,
        [](GameContext& c, hle::Guest& g) { g.ret(clndGetDayOfMonthFromDaysSinceApr5(c, g.arg<s32>(0))); });
    add(fns, 0x0017F170, "clndGetCurrentDay", true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetCurrentDay(c)); });
    add(fns, 0x0017F210, "clndGetWeekDay", true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetWeekDay(c, g.arg<s32>(0))); });
    add(fns, 0x0017F230, "clndGetCurrentWeekDay", true, [](GameContext& c, hle::Guest& g) { g.ret(clndGetCurrentWeekDay(c)); });
    add(fns, 0x0017F420, "clndIsHolidayOrSunday", true, [](GameContext& c, hle::Guest& g) { g.ret(clndIsHolidayOrSunday(c)); });
}

} // namespace p3fes::game::sles55354
