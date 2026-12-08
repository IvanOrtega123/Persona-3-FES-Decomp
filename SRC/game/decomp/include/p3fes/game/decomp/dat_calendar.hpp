// Calendar arithmetic: months, days, weekdays and holidays (upstream src/datCalendar.c).
#pragma once

#include "p3fes/game/decomp/game_context.hpp"

namespace p3fes::game::decomp {

enum CalendarMonth : s32 {
    CALENDAR_MONTH_JANUARY = 1,
    CALENDAR_MONTH_FEBRUARY,
    CALENDAR_MONTH_MARCH,
    CALENDAR_MONTH_APRIL,
    CALENDAR_MONTH_MAY,
    CALENDAR_MONTH_JUNE,
    CALENDAR_MONTH_JULY,
    CALENDAR_MONTH_AUGUST,
    CALENDAR_MONTH_SEPTEMBER,
    CALENDAR_MONTH_OCTOBER,
    CALENDAR_MONTH_NOVEMBER,
    CALENDAR_MONTH_DECEMBER,
    CALENDAR_MONTH_MAX
};

enum CalendarDay : s32 {
    CALENDAR_DAY_SUNDAY,
    CALENDAR_DAY_MONDAY,
    CALENDAR_DAY_TUESDAY,
    CALENDAR_DAY_WEDNESDAY,
    CALENDAR_DAY_THURSDAY,
    CALENDAR_DAY_FRIDAY,
    CALENDAR_DAY_SATURDAY,
    CALENDAR_DAY_MAX
};

// gNumOfDaysInMonths, indexed by month - 1.
[[nodiscard]] inline Array<s16> numOfDaysInMonths(GameContext& ctx) { return {ctx.guest(), ctx.at().numOfDaysInMonths}; }

s32 clndGetMonthFromDaysSinceApr5(GameContext& ctx, s32 daysSinceApr5);
s32 clndGetDaysSinceStartFromDate(GameContext& ctx, s32 month, s32 day);
s32 clndGetCurrentMonth(GameContext& ctx);
s32 clndGetDayOfMonthFromDaysSinceApr5(GameContext& ctx, s32 daysSinceApr5);
s32 clndGetCurrentDay(GameContext& ctx);
s32 clndGetWeekDay(GameContext& ctx, s32 daysSinceApr5);
u32 clndGetCurrentWeekDay(GameContext& ctx);
s32 clndIsHolidayOrSunday(GameContext& ctx);

} // namespace p3fes::game::decomp
