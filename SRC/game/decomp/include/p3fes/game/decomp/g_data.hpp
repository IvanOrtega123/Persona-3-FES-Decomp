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

// DatGlobal (gGlobalWork) member offsets. Upstream's layout (USA 0x00836200); the European
// gGlobalWork is at USA + 0x2380 and every offset below was seen in European code
// (sles55354_decomp.cpp cites the instructions).
namespace global_work {
inline constexpr u32 heroUnit = 0x24;            // DatUnit
inline constexpr u32 heroAcademicPoint = 0x60;   // heroStatus.socialStats
inline constexpr u32 heroCharmPoint = 0x62;
inline constexpr u32 heroCouragePoint = 0x64;
inline constexpr u32 heroExp = 0x68;             // heroStatus.exp
inline constexpr u32 activeSocialLink = 0x74;    // heroStatus.socialLink.activeSocialLink (s16)
inline constexpr u32 socialLinkStat = 0x76;      // heroStatus.socialLink.socialLinkStat (s8[])
inline constexpr u32 calendarWork = 0x59C;       // CalendarWork
inline constexpr u32 equippedPersona = 0x9A8;    // heroPersona.equippedPersona (s16, 0..11)
inline constexpr u32 heroPersonas = 0x9AC;       // heroPersona.personas: DatPersonaWork[12]
inline constexpr u32 flags = 0x401C;             // u32[FLG_MAX / 32]
inline constexpr u32 auxData = 0x42DC;           // s32[128]
inline constexpr u32 heroMoney = 0x44DC;         // s32
inline constexpr u32 partyIds = 0x44E0;          // s16[4]
} // namespace global_work

inline constexpr u32 kDatPersonaWorkSize = 0x34; // DatPersonaWork; its persona id (u16) is at +2
inline constexpr u32 kDatPcSize = 0x364;         // DatPc
inline constexpr u32 kDatUnitSize = 0x3C;        // DatUnit

// DatUnit member offsets (battle-facing stats of the hero or a party member).
namespace dat_unit {
inline constexpr u32 id = 0x2;
inline constexpr u32 id2 = 0x4;
inline constexpr u32 level = 0x6; // u8
inline constexpr u32 hp = 0x8;    // s16
inline constexpr u32 sp = 0xA;    // s16
inline constexpr u32 aiTactic = 0x10; // s8
} // namespace dat_unit

// DatPc member offsets (a party member other than the hero).
namespace dat_pc {
inline constexpr u32 unit = 0x4;
inline constexpr u32 academicPoint = 0x40; // socialStats
inline constexpr u32 charmPoint = 0x42;
inline constexpr u32 couragePoint = 0x44;
inline constexpr u32 personaId = 0xDE;     // persona.id (u16)
} // namespace dat_pc

inline constexpr s16 PC_HERO = 1;
inline constexpr s16 PC_MAX = 11;
inline constexpr u8 MAX_CHARACTER_LEVEL = 99;
inline constexpr s32 MONEY_MAX = 9999999;
inline constexpr s8 AI_TACTIC_ACT_FREELY = 1;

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

[[nodiscard]] inline CalendarWork calendarWork(GameContext& ctx)
{
    return {ctx.guest(), ctx.at().globalWork + global_work::calendarWork};
}
[[nodiscard]] inline Array<u32> globalFlags(GameContext& ctx) { return {ctx.guest(), ctx.at().globalWork + global_work::flags}; }
// A field of gGlobalWork.
template <hle::GuestScalar T>
[[nodiscard]] inline Ref<T> globalField(GameContext& ctx, u32 offset)
{
    return {ctx.guest(), ctx.at().globalWork + offset};
}
// gPcs[pcId]: the DatPc of party member pcId (2..11). Unchecked, as in the original.
[[nodiscard]] inline u32 pcRecord(GameContext& ctx, s16 pcId)
{
    return ctx.at().partyPcs + static_cast<u32>(pcId - 2) * kDatPcSize;
}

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
void datClearFlagAll(GameContext& ctx);

s16 datGetAcademicPoint(GameContext& ctx, s16 pcId);
s16 datGetCharmPoint(GameContext& ctx, s16 pcId);
s16 datGetCouragePoint(GameContext& ctx, s16 pcId);
u32 datGetPersonaId(GameContext& ctx, s16 pcId);
s32 datGetEquippedPersona(GameContext& ctx);
u32 datGetUnit(GameContext& ctx, s16 pcId); // guest address of the DatUnit
void datInitUnit(GameContext& ctx, s16 pcId);
void datSetLevel(GameContext& ctx, s16 pcId, u8 level);
void datSetHp(GameContext& ctx, s16 pcId, s16 hp);
void datSetSp(GameContext& ctx, s16 pcId, s16 sp);
void datSetExp(GameContext& ctx, s16 pcId, u32 exp);
u8 datLevelFromExp(GameContext& ctx, s32 exp);
s32 datGetAiTactic(GameContext& ctx, s16 pcId);

s8 datGetSocialLinkLevel(GameContext& ctx, s16 socialLink);
s16 datGetActiveSocialLink(GameContext& ctx);
void datSetActiveSocialLink(GameContext& ctx, s16 activeSocialLink);
s32 datGetMoney(GameContext& ctx);
void datSetMoney(GameContext& ctx, u32 money);
u32 datAddMoney(GameContext& ctx, s32 amount);
s16 datGetPartyId(GameContext& ctx, s32 idx);
void datSetPartyId(GameContext& ctx, s32 idx, s16 pcId);
s32 datGetAuxData(GameContext& ctx, s32 idx);
void datSetAuxData(GameContext& ctx, s32 idx, s32 value);
void datClearAuxData(GameContext& ctx);

} // namespace p3fes::game::decomp
