// Calendar arithmetic: months, days, weekdays and holidays.
// Upstream: src/datCalendar.c (USA addresses in the comments; the European ones are in
// game/sles55354/src/sles55354_decomp.cpp).
//
// Dates are counted in days since April 5 of the first in-game year (day 0). The game keeps the
// running values in 16-bit variables; the s16 locals below keep that wrap-around behaviour.
#include "p3fes/game/decomp/dat_calendar.hpp"

#include "p3fes/game/decomp/g_data.hpp"

namespace p3fes::game::decomp {

namespace {

// The entries of sHolidays: {month, day}, ended by month == -1.
struct Holiday {
    s16 month;
    s16 day;
};

Holiday holiday(GameContext& ctx, s32 index)
{
    const u32 entry = ctx.at().holidays + static_cast<u32>(index) * 4u;
    return {ctx.guest().load<s16>(entry), ctx.guest().load<s16>(entry + 2)};
}

// The month walk shared by the month and day lookups: starting from April 5 (day 4 of April,
// counted from 0), subtract whole months until the remainder fits in the current one.
struct MonthAndDay {
    s16 month;
    s16 dayIndex; // 0-based day of that month
};

MonthAndDay walkMonths(GameContext& ctx, s16 days)
{
    const Array<s16> daysInMonth = numOfDaysInMonths(ctx);
    s16 month = CALENDAR_MONTH_APRIL;
    while (true) {
        if (days < daysInMonth[month - 1]) break;
        days = static_cast<s16>(days - daysInMonth[month - 1]);
        month = static_cast<s16>(month + 1);
        if (month > CALENDAR_MONTH_DECEMBER) month = CALENDAR_MONTH_JANUARY;
    }
    return {month, days};
}

} // namespace

// USA 0x0017d830
s32 clndGetMonthFromDaysSinceApr5(GameContext& ctx, s32 daysSinceApr5)
{
    return walkMonths(ctx, static_cast<s16>(daysSinceApr5 + 4)).month;
}

// USA 0x0017d8b0. The inverse: days since April 5 of a month and day of the in-game year.
s32 clndGetDaysSinceStartFromDate(GameContext& ctx, s32 month, s32 day)
{
    const Array<s16> daysInMonth = numOfDaysInMonths(ctx);
    s32 dayAccumulator = 0;
    s32 m = CALENDAR_MONTH_APRIL;

    while (month != CALENDAR_MONTH_APRIL) {
        dayAccumulator += daysInMonth[m - 1];
        m++;
        month--;
        if (month == 0) month = CALENDAR_MONTH_DECEMBER;
        if (m == CALENDAR_MONTH_MAX) m = CALENDAR_MONTH_JANUARY;
    }

    return dayAccumulator + (day - 5); // the game starts on April 5th
}

// USA 0x0017d920
s32 clndGetCurrentMonth(GameContext& ctx)
{
    return walkMonths(ctx, static_cast<s16>(datGetDaysSinceApr5(ctx) + 4)).month;
}

// USA 0x0017d9c0. 1-based day of the month.
s32 clndGetDayOfMonthFromDaysSinceApr5(GameContext& ctx, s32 daysSinceApr5)
{
    return walkMonths(ctx, static_cast<s16>(daysSinceApr5 + 4)).dayIndex + 1;
}

// USA 0x0017da40
s32 clndGetCurrentDay(GameContext& ctx)
{
    return walkMonths(ctx, static_cast<s16>(datGetDaysSinceApr5(ctx) + 4)).dayIndex + 1;
}

// USA 0x0017dae0. April 5 of the first year is a Sunday (CALENDAR_DAY_SUNDAY = 0).
s32 clndGetWeekDay(GameContext& /*ctx*/, s32 daysSinceApr5)
{
    return (daysSinceApr5 + CALENDAR_DAY_MAX) % CALENDAR_DAY_MAX;
}

// USA 0x0017db00
u32 clndGetCurrentWeekDay(GameContext& ctx)
{
    const s32 daysSinceApr5 = datGetDaysSinceApr5(ctx);
    return static_cast<u32>((daysSinceApr5 + CALENDAR_DAY_MAX) % CALENDAR_DAY_MAX);
}

// USA 0x0017dcf0. Whether today is a Sunday or one of the holidays in sHolidays.
s32 clndIsHolidayOrSunday(GameContext& ctx)
{
    const s16 daysSinceApr5 = datGetDaysSinceApr5(ctx);
    if ((daysSinceApr5 + CALENDAR_DAY_MAX) % CALENDAR_DAY_MAX == CALENDAR_DAY_SUNDAY) {
        return true;
    }

    const s16 month = static_cast<s16>(clndGetMonthFromDaysSinceApr5(ctx, daysSinceApr5));
    const s16 day = static_cast<s16>(clndGetDayOfMonthFromDaysSinceApr5(ctx, daysSinceApr5));
    for (s16 i = 0; i < 0x164; i++) {
        const Holiday h = holiday(ctx, i);
        if (h.month == -1) break;
        if (month == h.month && day == h.day) return true;
    }
    return false;
}

} // namespace p3fes::game::decomp
