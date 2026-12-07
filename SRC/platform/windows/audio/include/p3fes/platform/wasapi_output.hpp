// Windows audio output through WASAPI shared mode (docs/audio-output.md, docs/platform-abstraction.md).
#pragma once

#include "p3fes/sound/audio_device.hpp"

#include <memory>
#include <string>

namespace p3fes::platform {

// Opens the default render device for 48 kHz stereo 16-bit output (Windows converts to the mix
// format). Nothing, with `error` set, when no device can be opened.
std::unique_ptr<sound::AudioDevice> openWasapiOutput(std::string* error = nullptr);

} // namespace p3fes::platform
