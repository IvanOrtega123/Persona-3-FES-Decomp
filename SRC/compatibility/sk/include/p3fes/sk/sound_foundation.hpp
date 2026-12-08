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
#include "p3fes/sk/se_sequencer.hpp"
#include "p3fes/sk/tracks.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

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

    // The module arguments LOADFILE received for a Standard Kit module, by file name
    // ("SKSOUND.IRX", "SKHSYNTH.IRX", "SKSESQ.IRX"; first load), or nothing when the module was not
    // loaded. SKSOUND's size the track table (tracks.hpp); without them, commands that need the
    // table stop. Module 1 (SKHSYNTH) and 4 (SKSESQ) have no handler (-0x136) when their module was
    // not loaded. Each module is asked once, at its first use.
    using ModuleArgs = std::function<std::optional<std::string>(std::string_view fileName)>;
    void setModuleArgs(ModuleArgs provider) { moduleArgs_ = std::move(provider); }

    // SKSOUND's tick (hard timer, 0x0EE0): every `tickInterval` microseconds it runs the
    // registered tick functions; SKSESQ's (0x0230) runs MODSESQ. Default 0x1047 us (240 Hz);
    // module argument "tickresolution=N" (1-960 Hz) sets 1000000 / N, an invalid N 240 Hz
    // (SKSOUND 0x0014-0x0110).
    static constexpr std::uint32_t kDefaultTickInterval = 0x1047;
    static std::uint32_t tickIntervalFromArgs(std::string_view args)
    {
        static constexpr std::string_view key = "tickresolution=";
        std::uint32_t interval = kDefaultTickInterval;
        std::size_t pos = 0;
        while (pos < args.size()) {
            std::size_t end = args.find('\0', pos);
            if (end == std::string_view::npos) end = args.size();
            const std::string arg(args.substr(pos, end - pos));
            pos = end + 1;
            if (arg.size() <= key.size() || arg.compare(0, key.size(), key) != 0) continue;
            if (!std::isdigit(static_cast<unsigned char>(arg[key.size()]))) continue;
            long n = std::strtol(arg.c_str() + key.size(), nullptr, 10);
            if (n < 1 || n > 0x3C0) n = 240;
            interval = static_cast<std::uint32_t>(1000000 / n);
        }
        return interval;
    }
    // Runs SKSOUND's ticks due by `guestSeconds` of guest time (catch-up limited to one second).
    void advance(double guestSeconds);
    // Where SKSESQ's MODSESQ sends its SE packets (the synth).
    void setSeSink(SeEngine::Sink sink);

    [[nodiscard]] const HardwareSynth* hardwareSynth() const noexcept { return hsyn_ ? &*hsyn_ : nullptr; }
    [[nodiscard]] const SeSequencer* seSequencer() const noexcept { return sesq_ ? &*sesq_ : nullptr; }
    [[nodiscard]] const Tracks* tracks() const noexcept { return tracks_ ? &*tracks_ : nullptr; }

private:
    Tracks* trackTable();
    std::uint32_t tickInterval();
    hle::HookOutcome module0(runtime::GuestMemory& m, std::uint32_t buffer, std::uint32_t& result);
    hle::HookOutcome setting(std::uint32_t sub, std::uint32_t a1, std::uint32_t a2, std::uint32_t a3, std::uint32_t& result);

    audio::Libsd& sd_;
    std::function<void(const std::string&)> log_;
    std::span<const std::uint8_t> iopRam_;
    ModuleArgs moduleArgs_;
    std::optional<HardwareSynth> hsyn_;
    std::optional<SeSequencer> sesq_;
    std::optional<Tracks> tracks_;
    SeEngine::Sink seSink_;
    std::uint32_t tickInterval_ = 0;
    std::uint64_t ticks_ = 0;
};

} // namespace p3fes::sk
