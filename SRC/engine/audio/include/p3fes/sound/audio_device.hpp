// A host audio output the mixer can feed (docs/audio-output.md). Platform backends implement it
// (platform/windows: WASAPI); nothing here depends on an operating system.
#pragma once

#include <cstdint>
#include <span>

namespace p3fes::sound {

class AudioDevice {
public:
    virtual ~AudioDevice() = default;
    // Queues 48 kHz stereo 16-bit frames for playback. When more than the device's queue limit is
    // waiting, the oldest frames are dropped (emulation ran ahead of real time).
    virtual void submit(std::span<const std::int16_t> stereo) = 0;
    [[nodiscard]] virtual std::uint64_t underruns() const = 0; // device asked, nothing queued
    [[nodiscard]] virtual std::uint64_t dropped() const = 0;   // frames dropped for being too far ahead
};

} // namespace p3fes::sound
