// Global game data: event flags and the calendar's date and time.
// Upstream: src/Main/g_data.c (USA addresses in the comments; the European ones are in
// game/sles55354/src/sles55354_decomp.cpp).
#include "p3fes/game/decomp/g_data.hpp"

#include "p3fes/game/decomp/dat_calendar.hpp"

namespace p3fes::game::decomp {

// USA 0x0016ef20
s16 datGetDaysSinceApr5(GameContext& ctx)
{
    return calendarWork(ctx).daysSinceApr5;
}

// USA 0x0016ef30
u8 datGetTime(GameContext& ctx)
{
    return calendarWork(ctx).time;
}

// USA 0x0016ef40
s16 datGetDaysSkipTarget(GameContext& ctx)
{
    return calendarWork(ctx).daysSkipTarget;
}

// USA 0x0016ef50
u8 datGetTimeSkipTarget(GameContext& ctx)
{
    return calendarWork(ctx).timeSkipTarget;
}

// USA 0x0016ef60
u32 datGetSkipToTarget(GameContext& ctx)
{
    return calendarWork(ctx).skipToTarget;
}

// USA 0x0016ef70. Moves the calendar to a day and sets the FLG_DAY_* flags for it.
void datSetDaysSinceApr5(GameContext& ctx, s16 daysSinceApr5)
{
    datSetFlag(ctx, FLG_DAY_IS_MONDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_TUESDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_WEDNESDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_THURSDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_FRIDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_SATURDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_SUNDAY, false);
    datSetFlag(ctx, FLG_DAY_IS_DAYOFF, false);

    CalendarWork calendar = calendarWork(ctx);
    if (daysSinceApr5 != calendar.daysSinceApr5) {
        // A new day: the two daily updates (not rewritten yet) and flag 2444 cleared.
        ctx.call(ctx.at().calendarDayChangedA);
        ctx.call(ctx.at().calendarDayChangedB);
        datSetFlag(ctx, FLG_2444, false);
    }

    calendar.daysSinceApr5 = daysSinceApr5;

    switch (clndGetCurrentWeekDay(ctx)) {
    case CALENDAR_DAY_SUNDAY: datSetFlag(ctx, FLG_DAY_IS_SUNDAY, true); break;
    case CALENDAR_DAY_MONDAY: datSetFlag(ctx, FLG_DAY_IS_MONDAY, true); break;
    case CALENDAR_DAY_TUESDAY: datSetFlag(ctx, FLG_DAY_IS_TUESDAY, true); break;
    case CALENDAR_DAY_WEDNESDAY: datSetFlag(ctx, FLG_DAY_IS_WEDNESDAY, true); break;
    case CALENDAR_DAY_THURSDAY: datSetFlag(ctx, FLG_DAY_IS_THURSDAY, true); break;
    case CALENDAR_DAY_FRIDAY: datSetFlag(ctx, FLG_DAY_IS_FRIDAY, true); break;
    case CALENDAR_DAY_SATURDAY: datSetFlag(ctx, FLG_DAY_IS_SATURDAY, true); break;
    default: break;
    }

    if (clndIsHolidayOrSunday(ctx)) {
        datSetFlag(ctx, FLG_DAY_IS_DAYOFF, true);
    }
}

// USA 0x0016f150
void datSetTime(GameContext& ctx, u8 time)
{
    calendarWork(ctx).time = time;
}

// USA 0x0016f160
void datSetDaysSkipTarget(GameContext& ctx, s16 days)
{
    calendarWork(ctx).daysSkipTarget = days;
}

// USA 0x0016f170
void datSetTimeSkipTarget(GameContext& ctx, u8 time)
{
    calendarWork(ctx).timeSkipTarget = time;
}

// USA 0x0016f180
void datSetSkipToTarget(GameContext& ctx, u32 value)
{
    calendarWork(ctx).skipToTarget = value;
}

// USA 0x0016f190. Whether event flag `bit` is set.
u32 datGetFlag(GameContext& ctx, s32 bit)
{
    const s32 idx = bit / 32;
    const s32 mask = bit % 32;
    // The EE shifts by the low five bits of the count, which is what `& 31` spells out for a
    // negative remainder (C++ leaves a negative shift undefined).
    return (globalFlags(ctx)[idx] & (1u << (mask & 31))) != 0;
}

// USA 0x0016f1f0. Sets or clears event flag `bit`.
void datSetFlag(GameContext& ctx, s32 bit, u32 enabled)
{
    if (!(bit >= 0 && bit < FLG_MAX)) {
        ctx.call(ctx.at().kAssert, {ctx.at().gDataSourceFile, 1933});
    }

    if (bit == 4982) {
        ctx.call(ctx.at().printf, {ctx.at().hitString}); // a leftover debug print: "hit \n"
    }

    const s32 idx = bit / 32;
    const u32 mask = 1u << ((bit % 32) & 31);

    if (enabled) {
        globalFlags(ctx)[idx] |= mask;
    } else {
        globalFlags(ctx)[idx] &= ~mask;
    }
}

} // namespace p3fes::game::decomp

namespace p3fes::game::decomp {

namespace {

// K_ASSERT(condition, line) in g_data.c: the game's assert handler, still guest code.
void kAssert(GameContext& ctx, bool condition, s32 line)
{
    if (!condition) ctx.call(ctx.at().kAssert, {ctx.at().gDataSourceFile, line});
}

bool isHero(s16 pcId) { return pcId == PC_HERO; }

} // namespace

// USA 0x0016f2e0. Clears every event flag.
void datClearFlagAll(GameContext& ctx)
{
    Array<u32> flags = globalFlags(ctx);
    for (s32 i = 0; i < FLG_MAX / 32; i++) flags[i] = 0;
}

// USA 0x0016c6f0
s16 datGetAcademicPoint(GameContext& ctx, s16 pcId)
{
    if (isHero(pcId)) return globalField<s16>(ctx, global_work::heroAcademicPoint);
    return ctx.guest().load<s16>(pcRecord(ctx, pcId) + dat_pc::academicPoint);
}

// USA 0x0016c740
s16 datGetCharmPoint(GameContext& ctx, s16 pcId)
{
    if (isHero(pcId)) return globalField<s16>(ctx, global_work::heroCharmPoint);
    return ctx.guest().load<s16>(pcRecord(ctx, pcId) + dat_pc::charmPoint);
}

// USA 0x0016c790
s16 datGetCouragePoint(GameContext& ctx, s16 pcId)
{
    if (isHero(pcId)) return globalField<s16>(ctx, global_work::heroCouragePoint);
    return ctx.guest().load<s16>(pcRecord(ctx, pcId) + dat_pc::couragePoint);
}

// USA 0x0016c860. The hero's equipped persona, or a party member's own persona.
u32 datGetPersonaId(GameContext& ctx, s16 pcId)
{
    if (isHero(pcId)) {
        const s16 equipped = globalField<s16>(ctx, global_work::equippedPersona);
        kAssert(ctx, equipped < 12, 633);
        return ctx.guest().load<u16>(ctx.at().globalWork + global_work::heroPersonas +
                                     static_cast<u32>(equipped) * kDatPersonaWorkSize + 2);
    }
    return ctx.guest().load<u16>(pcRecord(ctx, pcId) + dat_pc::personaId);
}

// USA 0x0016c910
s32 datGetEquippedPersona(GameContext& ctx)
{
    return globalField<s16>(ctx, global_work::equippedPersona);
}

// USA 0x0016cd60. Guest address of a character's DatUnit.
u32 datGetUnit(GameContext& ctx, s16 pcId)
{
    if (isHero(pcId)) return ctx.at().globalWork + global_work::heroUnit;
    kAssert(ctx, pcId < PC_MAX, 737);
    return pcRecord(ctx, pcId) + dat_pc::unit;
}

// USA 0x0016cdf0. Clears a character's DatUnit and gives it its ids and the default tactic.
void datInitUnit(GameContext& ctx, s16 pcId)
{
    const u32 unit = isHero(pcId) ? ctx.at().globalWork + global_work::heroUnit : pcRecord(ctx, pcId) + dat_pc::unit;
    ctx.guest().memory().fill(unit, kDatUnitSize, 0);
    ctx.guest().store<s16>(unit + dat_unit::id, pcId);
    ctx.guest().store<s16>(unit + dat_unit::id2, pcId);
    ctx.guest().store<s8>(unit + dat_unit::aiTactic, AI_TACTIC_ACT_FREELY);
}

// USA 0x0016cef0. Only the hero's level is stored here; party levels come from their personas.
void datSetLevel(GameContext& ctx, s16 pcId, u8 level)
{
    if (isHero(pcId)) {
        ctx.guest().store<u8>(ctx.at().globalWork + global_work::heroUnit + dat_unit::level, level);
    } else {
        kAssert(ctx, false, 770);
    }
}

// USA 0x0016cf40
void datSetHp(GameContext& ctx, s16 pcId, s16 hp)
{
    const u32 unit = isHero(pcId) ? ctx.at().globalWork + global_work::heroUnit : pcRecord(ctx, pcId) + dat_pc::unit;
    ctx.guest().store<s16>(unit + dat_unit::hp, hp);
}

// USA 0x0016cf90
void datSetSp(GameContext& ctx, s16 pcId, s16 sp)
{
    const u32 unit = isHero(pcId) ? ctx.at().globalWork + global_work::heroUnit : pcRecord(ctx, pcId) + dat_pc::unit;
    ctx.guest().store<s16>(unit + dat_unit::sp, sp);
}

// USA 0x0016d230. Only the hero's experience is stored here.
void datSetExp(GameContext& ctx, s16 pcId, u32 exp)
{
    if (isHero(pcId)) {
        globalField<u32>(ctx, global_work::heroExp) = exp;
    } else {
        kAssert(ctx, false, 858);
    }
}

// USA 0x0016d280. The level an experience total reaches (sPlayerExpThreshold, 99 entries).
u8 datLevelFromExp(GameContext& ctx, s32 exp)
{
    const Array<s32> threshold{ctx.guest(), ctx.at().playerExpThreshold};
    u8 level = 0;
    for (u8 index = 0; index < MAX_CHARACTER_LEVEL; index++) {
        if (exp < threshold[index]) return level;
        level++;
    }
    return MAX_CHARACTER_LEVEL;
}

// USA 0x0016dd80
s32 datGetAiTactic(GameContext& ctx, s16 pcId)
{
    const u32 unit = isHero(pcId) ? ctx.at().globalWork + global_work::heroUnit : pcRecord(ctx, pcId) + dat_pc::unit;
    return ctx.guest().load<s8>(unit + dat_unit::aiTactic);
}

// USA 0x0016dba0
s8 datGetSocialLinkLevel(GameContext& ctx, s16 socialLink)
{
    return ctx.guest().load<s8>(ctx.at().globalWork + global_work::socialLinkStat + static_cast<u32>(socialLink));
}

// USA 0x0016dd40
s16 datGetActiveSocialLink(GameContext& ctx)
{
    return globalField<s16>(ctx, global_work::activeSocialLink);
}

// USA 0x0016e920
void datSetActiveSocialLink(GameContext& ctx, s16 activeSocialLink)
{
    globalField<s16>(ctx, global_work::activeSocialLink) = activeSocialLink;
}

// USA 0x0016dd50
s32 datGetMoney(GameContext& ctx)
{
    return globalField<s32>(ctx, global_work::heroMoney);
}

// USA 0x0016e930
void datSetMoney(GameContext& ctx, u32 money)
{
    kAssert(ctx, money <= static_cast<u32>(MONEY_MAX), 1674);
    globalField<u32>(ctx, global_work::heroMoney) = money;
}

// USA 0x0016e9b0. Adds (or removes) money, clamped to 0..9,999,999; returns the new total.
u32 datAddMoney(GameContext& ctx, s32 amount)
{
    // The sum wraps like the MIPS addu.
    s32 finalMoney = static_cast<s32>(static_cast<u32>(amount) + static_cast<u32>(datGetMoney(ctx)));
    if (finalMoney > MONEY_MAX) {
        finalMoney = MONEY_MAX;
    } else if (finalMoney < 0) {
        finalMoney = 0;
    }
    kAssert(ctx, static_cast<u32>(finalMoney) <= static_cast<u32>(MONEY_MAX), 1674);
    globalField<s32>(ctx, global_work::heroMoney) = finalMoney;
    return static_cast<u32>(finalMoney);
}

// USA 0x0016dd60
s16 datGetPartyId(GameContext& ctx, s32 idx)
{
    return Array<s16>{ctx.guest(), ctx.at().globalWork + global_work::partyIds}[idx];
}

// USA 0x0016e990
void datSetPartyId(GameContext& ctx, s32 idx, s16 pcId)
{
    Array<s16>{ctx.guest(), ctx.at().globalWork + global_work::partyIds}[idx] = pcId;
}

// USA 0x0016f380
s32 datGetAuxData(GameContext& ctx, s32 idx)
{
    kAssert(ctx, idx < 128, 2001);
    return Array<s32>{ctx.guest(), ctx.at().globalWork + global_work::auxData}[idx];
}

// USA 0x0016f3e0
void datSetAuxData(GameContext& ctx, s32 idx, s32 value)
{
    kAssert(ctx, idx < 128, 2007);
    Array<s32>{ctx.guest(), ctx.at().globalWork + global_work::auxData}[idx] = value;
}

// USA 0x0016f450. Clears the first 127 aux values (the last one is kept, as in the original).
void datClearAuxData(GameContext& ctx)
{
    Array<s32> aux{ctx.guest(), ctx.at().globalWork + global_work::auxData};
    for (s32 i = 0; i < 0x7f; i++) aux[i] = 0;
}

} // namespace p3fes::game::decomp
