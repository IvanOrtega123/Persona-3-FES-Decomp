// The readable C++ game functions (game/decomp) bound to the SLES-55354 executable
// (docs/native-game-code.md): entry addresses, and the data and function addresses they use.
#pragma once

#include "p3fes/game/decomp/game_context.hpp"
#include "p3fes/hle/native_functions.hpp"

namespace p3fes::game::sles55354 {

// The European executable's addresses for game/decomp.
[[nodiscard]] const decomp::GameAddresses& decompAddresses();

// Adds every rewritten function at its SLES-55354 entry point.
void addDecompFunctions(hle::NativeFunctions& functions);

} // namespace p3fes::game::sles55354
