// Native replacements bound to the SLES-55354 executable (docs/libmc2-replacement.md, section
// "Bindings"). Addresses are entry points of library code linked into this executable; other
// regions need their own table.
#pragma once

#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/libmc2/libmc2.hpp"

namespace p3fes::game::sles55354 {

// Binds every libmc2 entry point the executable contains: the ones the game uses run natively,
// the rest stop the run with their address, so no original libmc2 code (and thus no DBCMAN socket
// traffic to MC2_S1.IRX) ever executes.
void bindLibmc2(hle::FunctionHooks& hooks, libmc2::Libmc2& mc);

} // namespace p3fes::game::sles55354
