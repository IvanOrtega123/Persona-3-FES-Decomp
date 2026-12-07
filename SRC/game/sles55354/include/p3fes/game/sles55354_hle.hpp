// Native replacements bound to the SLES-55354 executable (docs/libmc2-replacement.md, section
// "Bindings"). Addresses are entry points of library code linked into this executable; other
// regions need their own table.
#pragma once

#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/libmc2/libmc2.hpp"
#include "p3fes/libsdr/libsdr.hpp"
#include "p3fes/sk/sound_foundation.hpp"
#include "p3fes/sofdec/mw_player.hpp"

namespace p3fes::game::sles55354 {

// Binds every libmc2 entry point the executable contains: the ones the game uses run natively,
// the rest stop the run with their address, so no original libmc2 code (and thus no DBCMAN socket
// traffic to MC2_S1.IRX) ever executes.
void bindLibmc2(hle::FunctionHooks& hooks, libmc2::Libmc2& mc);

// Where this executable's libsdr keeps its completion function and $gp (docs/sound-replacement.md).
libsdr::LibsdrConfig libsdrConfig();

// Binds the libsdr entry points (docs/sound-replacement.md): remote init, remote call and the
// callback thread init/quit run natively; the EE-to-IOP transfer stops. The completion-function
// setter stays original code (it only writes two EE words).
void bindLibsdr(hle::FunctionHooks& hooks, libsdr::Libsdr& sdr);

// The game loads SKSOUND.IRX, which serves libsdr user command 0x90F0: route it to the native
// Standard Kit command handler.
void bindStandardKit(libsdr::Libsdr& sdr, sk::SoundFoundation& foundation);

// Binds the CRI Sofdec movie player calls the game makes (docs/video-playback.md): movies are
// decoded natively instead of by the library's IPU driver. The library's init and its per-frame
// server stay original code; with no handle of the library's own, they never reach the IPU.
void bindSofdec(hle::FunctionHooks& hooks, sofdec::MwPlayer& player);

} // namespace p3fes::game::sles55354
