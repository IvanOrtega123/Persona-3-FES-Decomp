// Native handling of the Standard Kit sound commands (docs/sound-replacement.md).
//
// The game's EE code builds 0x40-byte command buffers and sends them as libsdr user command
// 0x90F0, which SKSOUND.IRX ("StandardKit/Sound/Foundation", PsIIsksound 3100) registers with
// SDRDRV. SKSOUND passes each buffer to the handler a Standard Kit module registered for the
// buffer's module number (byte 3 & 0x7F); it serves module 0 itself, SKHSYNTH and SKSESQ register
// others. This class does what SKSOUND's module 0 does, against the native libsd state; the
// layout and every behaviour below were read from SKSOUND.IRX (offsets in the docs).
#pragma once

#include "p3fes/audio/libsd.hpp"
#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/sk/hardware_synth.hpp"
#include "p3fes/sk/tracks.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace p3fes::sk {

// SKSOUND's error result for an unknown module, kind or subcommand (-0x136).
constexpr std::uint32_t kErrorUnknown = 0xFFFFFECAu;

class SoundFoundation {
public:
    // `iopRam`: the HLE IOP RAM, the source of voice transfers (empty: they stop).
    explicit SoundFoundation(audio::Libsd& sd, std::function<void(const std::string&)> log = {},
                             std::span<const std::uint8_t> iopRam = {});

    // The libsdr user command handler: reads the buffer at `buffer` and sets `result`.
    hle::HookOutcome command(runtime::GuestMemory& m, std::uint32_t buffer, std::uint32_t size, std::uint32_t& result);

    // Module 1 (SKHSYNTH): the provider gives SKHSYNTH's module arguments as LOADFILE received them
    // (first load), or nothing when SKHSYNTH was not loaded (then module 1 has no handler: -0x136).
    // Asked once, at the first module 1 command.
    void setHardwareSynthArgs(std::function<std::optional<std::string>()> provider) { hsynArgs_ = std::move(provider); }
    [[nodiscard]] const HardwareSynth* hardwareSynth() const noexcept { return hsyn_ ? &*hsyn_ : nullptr; }

    // SKSOUND's own module arguments as LOADFILE received them; they size the track table
    // (tracks.hpp). Asked once, when the table is first needed. Without a provider, or when it gives
    // nothing, commands that need the table stop.
    void setSoundArgs(std::function<std::optional<std::string>()> provider) { soundArgs_ = std::move(provider); }
    [[nodiscard]] const Tracks* tracks() const noexcept { return tracks_ ? &*tracks_ : nullptr; }

private:
    Tracks* trackTable();
    hle::HookOutcome module0(runtime::GuestMemory& m, std::uint32_t buffer, std::uint32_t& result);
    hle::HookOutcome setting(std::uint32_t sub, std::uint32_t a1, std::uint32_t a2, std::uint32_t a3, std::uint32_t& result);

    audio::Libsd& sd_;
    std::function<void(const std::string&)> log_;
    std::span<const std::uint8_t> iopRam_;
    std::function<std::optional<std::string>()> hsynArgs_;
    std::optional<HardwareSynth> hsyn_;
    std::function<std::optional<std::string>()> soundArgs_;
    std::optional<Tracks> tracks_;
};

} // namespace p3fes::sk
