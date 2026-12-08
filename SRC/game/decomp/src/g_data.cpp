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
        ctx.call(ctx.at().kAssert, {ctx.at().setFlagSourceFile, 1933});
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
