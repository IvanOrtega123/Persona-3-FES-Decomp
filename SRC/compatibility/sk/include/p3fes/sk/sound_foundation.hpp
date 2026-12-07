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

#include <cstdint>
#include <functional>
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

private:
    hle::HookOutcome module0(runtime::GuestMemory& m, std::uint32_t buffer, std::uint32_t& result);
    hle::HookOutcome setting(std::uint32_t sub, std::uint32_t a1, std::uint32_t a2, std::uint32_t a3, std::uint32_t& result);

    audio::Libsd& sd_;
    std::function<void(const std::string&)> log_;
    std::span<const std::uint8_t> iopRam_;
};

} // namespace p3fes::sk
