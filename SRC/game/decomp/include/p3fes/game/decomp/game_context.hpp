// Persona 3 FES game code rewritten as readable C++ (docs/native-game-code.md).
//
// The code in game/decomp is region-independent: it follows the game's logic as reconstructed by
// the USA matching decompilation (Megami-Decomps/p3fes-decomp, CC0), checked against the European
// executable by the shadow verifier. It never contains an address: where the original reads a
// global or calls a function that has no C++ version yet, it asks GameAddresses, which each
// executable's bindings fill in (game/sles55354 for Europe).
//
// Names follow the upstream decomp; each function names its upstream source unit and USA address
// so the two can be read side by side.
#pragma once

#include "p3fes/hle/guest.hpp"

#include <cstdint>

namespace p3fes::game::decomp {

using u8 = std::uint8_t;
using s8 = std::int8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;

using hle::Array;
using hle::Ref;

// Where one executable keeps what the C++ needs. Data addresses are in guest memory; function
// addresses are guest code the C++ still calls on the interpreter.
struct GameAddresses {
    // --- data (g_data.c, datCalendar.c) ---
    u32 globalWork = 0;         // gGlobalWork (DatGlobal: the save data; layout in g_data.hpp)
    u32 partyPcs = 0;           // gPartyPcs: DatPc[10] for pc ids 2..11 (gPcs is it biased by two)
    u32 playerExpThreshold = 0; // sPlayerExpThreshold: u32[99], experience needed per level
    u32 numOfDaysInMonths = 0;  // gNumOfDaysInMonths: s16[12], January first
    u32 holidays = 0;           // sHolidays: {s16 month, s16 day}[], ended by month == -1
    u32 gDataSourceFile = 0;    // g_data.c's source-file string, passed to K_Assert
    u32 hitString = 0;          // "hit \n", printed by datSetFlag for flag 4982

    // --- guest functions not rewritten yet ---
    u32 kAssert = 0;            // K_Assert(const char* file, s32 line)
    u32 printf = 0;             // printf(const char* format, ...)
    u32 calendarDayChangedA = 0; // FUN_00172890 (USA): called by datSetDaysSinceApr5 on a new day
    u32 calendarDayChangedB = 0; // FUN_00172e10 (USA): likewise, after it
};

// The running game as the C++ sees it: guest memory and registers, plus the executable's addresses.
class GameContext {
public:
    GameContext(hle::Guest& guest, const GameAddresses& addresses) : guest_(guest), at_(addresses) {}

    [[nodiscard]] hle::Guest& guest() noexcept { return guest_; }
    [[nodiscard]] const GameAddresses& at() const noexcept { return at_; }

    // Calls guest code that has no C++ version yet; returns its $v0 (low 32 bits).
    u32 call(u32 function, std::initializer_list<std::int64_t> args = {})
    {
        return static_cast<u32>(guest_.call(function, args));
    }

private:
    hle::Guest& guest_;
    const GameAddresses& at_;
};

} // namespace p3fes::game::decomp
