// The game code converted from the upstream decompilation (game/port, docs/native-game-code.md)
// bound to the SLES-55354 executable: its addresses for the upstream (USA) functions, data and
// string literals the converted code names, and each converted function at its European entry.
#pragma once

#include "p3fes/hle/native_functions.hpp"

namespace p3fes::game::sles55354 {

// Installs the European address resolver for the converted code (idempotent).
void installPortResolver();

// Adds every converted function at its SLES-55354 entry, except entries `functions` already has
// (the hand-written game/decomp functions). Returns how many were added.
std::size_t addPortedFunctions(hle::NativeFunctions& functions);

} // namespace p3fes::game::sles55354
