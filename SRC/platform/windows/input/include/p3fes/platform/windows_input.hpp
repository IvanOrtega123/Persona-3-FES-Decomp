// Windows input backend (docs/input.md): XInput gamepads and the keyboard.
#pragma once

#include "p3fes/input/host_input.hpp"

#include <memory>

namespace p3fes::platform {

// Reads the first connected XInput controller (Xbox and XInput-compatible pads) and the keyboard.
// Keys count only while a window of this process has the focus, so typing elsewhere does not
// reach the game.
std::unique_ptr<input::InputSource> openWindowsInput();

} // namespace p3fes::platform
