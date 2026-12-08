// Global game data: event flags and the calendar's date and time (upstream src/Main/g_data.c).
#pragma once

#include "p3fes/game/decomp/game_context.hpp"

namespace p3fes::game::decomp {

inline constexpr s32 FLG_MAX = 5632; // number of event flags (g_flags.h)

// Event flags that datSetDaysSinceApr5 maintains (g_flags.h).
inline constexpr s32 FLG_DAY_IS_MONDAY = 2568;
inline constexpr s32 FLG_DAY_IS_TUESDAY = 2569;
inline constexpr s32 FLG_DAY_IS_WEDNESDAY = 2570;
inline constexpr s32 FLG_DAY_IS_THURSDAY = 2571;
inline constexpr s32 FLG_DAY_IS_FRIDAY = 2572;
inline constexpr s32 FLG_DAY_IS_SATURDAY = 2573;
inline constexpr s32 FLG_DAY_IS_SUNDAY = 2574;
inline constexpr s32 FLG_DAY_IS_DAYOFF = 2575; // a holiday or a Sunday
inline constexpr s32 FLG_2444 = 2444;          // cleared on every new day; meaning unknown upstream

// gGlobalWork.calendarWork. Offsets measured in the European executable (datGetTime and friends).
struct CalendarWork {
    Ref<s16> daysSinceApr5;  // +0x0: day 0 is April 5 of the first year
    Ref<u8> time;            // +0x2: time of day slot
    Ref<u32> skipToTarget;   // +0x4
    Ref<s16> daysSkipTarget; // +0x8
    Ref<u8> timeSkipTarget;  // +0xA

    CalendarWork(hle::Guest& g, u32 base)
        : daysSinceApr5(g, base + 0x0), time(g, base + 0x2), skipToTarget(g, base + 0x4),
          daysSkipTarget(g, base + 0x8), timeSkipTarget(g, base + 0xA)
    {
    }
};

[[nodiscard]] inline CalendarWork calendarWork(GameContext& ctx) { return {ctx.guest(), ctx.at().calendarWork}; }
[[nodiscard]] inline Array<u32> globalFlags(GameContext& ctx) { return {ctx.guest(), ctx.at().globalFlags}; }

s16 datGetDaysSinceApr5(GameContext& ctx);
u8 datGetTime(GameContext& ctx);
s16 datGetDaysSkipTarget(GameContext& ctx);
u8 datGetTimeSkipTarget(GameContext& ctx);
u32 datGetSkipToTarget(GameContext& ctx);
void datSetDaysSinceApr5(GameContext& ctx, s16 daysSinceApr5);
void datSetTime(GameContext& ctx, u8 time);
void datSetDaysSkipTarget(GameContext& ctx, s16 days);
void datSetTimeSkipTarget(GameContext& ctx, u8 time);
void datSetSkipToTarget(GameContext& ctx, u32 value);
u32 datGetFlag(GameContext& ctx, s32 bit);
void datSetFlag(GameContext& ctx, s32 bit, u32 enabled);

} // namespace p3fes::game::decomp
