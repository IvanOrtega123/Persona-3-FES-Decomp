// Standard Kit module 4, served by SKSESQ.IRX ("StandardKit/Sound/SE_Seq_Player", PsIIsksesq 3100,
// docs/sound-replacement.md). Offsets are in the .text of the copy the game loads,
// cdrom0:\LIB31\SKSESQ.IRX (DATA.CVM's IRX_NEW holds a different build).
//
// Fact: SKSESQ registers its command handler 0x1100 for module 4 through SKSOUND export 17. The
// handler dispatches on the kind at +4 with arguments from +8: kind 0 -> 0x0770, 1 -> 0x0B44,
// 2 -> 0x0CFC, 3 -> 0x0FE0; other kinds return -0x136.
//
// Module arguments (0x0000-0x0170): "maxtrack=" sets the player count (0x19F4) and "maxentry="
// the sequence-data slot count (0x19F8); both default to 4 and accept 1-16.
//
// Kind 0 subcommands 0 and 0xA (0x07D8, same code) register sequence data: slot (-1 = the first
// slot whose flags & 1 are 0; full or slot >= maxentry: -0x65), then IOP address and size. A slot
// is 0xC bytes {+0 flags |= 1, +4 IOP address, +8 size}; the result is the slot. An explicit slot is
// overwritten without a check. Other subcommands than 0, 5 and 0xA return -0x136.
//
// Subcommand 5 (0x08A0) attaches sequence data to a SKSOUND track: arguments track (-1 = SKSOUND
// export 16, the first free track; >= track count: -0x65; flags & 1 set: -0xCA) and slot
// (>= maxentry: -0x65; no data: -0xC9). It takes the first free player (players hold the track,
// -1 when free; none free: -0x65) and calls MODSESQ export 6 (non-zero: -0x192). On success it
// initialises the player's state (0x1A0C), stores the track in the player, calls SKSOUND export
// 11 (track, slot, 0xA) and export 9 (flags | 1), then SKHSYNTH export 9 = kind 2 (track, 2, 1, 1)
// (negative: -0x66). The result is the track.
//
// After a successful load SKSESQ sets the player's MODSESQ instance (0x1A0C + player * 0xA48): port
// +0xC = the player, volume 0x7F, pan 0x40, tempo 1000 (0x0A5C-0x0AE0).
//
// Kind 2 (0x0CFC): arguments track, subcommand, then a tag that must be 0xA (else the result is
// 0) and the subcommand's own words. The track must be below the track count (else -0x65), have
// flags & 3 == 3 (else -0xC9) and SKSOUND word +8 == 0xA (export 15; else -0x66); the player
// holding it is searched (none: -0x65).
//   Subcommands 0 and 7 (play): set, sequence. MODSESQ export 7 selects them (negative: -0x66),
//   export 9 starts the state with mode 0x101 (subcommand 0: freed when it ends) or 1
//   (subcommand 7; non-zero: -0x12F); the track's flags gain 0x80010. The result is the state id.
//   Subcommand 2 (stop): the id. Needs track flag 0x80000 (else -0x66); export 9 mode 0 (non-zero:
//   -0x130), then export 8 frees it (non-zero: -0x12E). The result is 0.
//   Other subcommands: -0x136.
//
// Kind 3 (0x0FE0): arguments track, subcommand, tag 0xA, id. Track below the count and held by a
// player (else -0x65). Subcommand 0 asks MODSESQ export 11 (playing), 1 export 12 (ended), 3
// export 10 (the state's flags); a negative answer (no such state) becomes -0x12B. Other
// subcommands: -0x136. Unknown: with a tag other than 0xA SKSESQ returns whatever register t1
// held (uninitialised); the native side returns 0.
//
// Implemented natively: the sequence-data table, the attach, kind 2, and MODSESQ itself
// (se_engine.hpp) ticked at SKSOUND's rate, and kind 3. Kind 1 still stops the run with its arguments.
#pragma once

#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/sk/hardware_synth.hpp"
#include "p3fes/sk/se_engine.hpp"
#include "p3fes/sk/tracks.hpp"

#include <array>
#include <span>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::sk {

class SeSequencer {
public:
    static constexpr unsigned kDefaultCount = 4; // SKSESQ 0x0014
    static constexpr std::uint32_t kErrorNoSlot = 0xFFFFFF9Bu; // -0x65

    struct Sequence {
        std::uint32_t flags = 0, iop = 0, size = 0;
    };

    static constexpr std::uint32_t kErrorTrackBusy = 0xFFFFFF36u; // -0xCA
    static constexpr std::uint32_t kErrorNoData = 0xFFFFFF37u; // -0xC9
    static constexpr std::uint32_t kErrorSynth = 0xFFFFFF9Au; // -0x66
    static constexpr std::uint32_t kFreePlayer = 0xFFFFFFFFu;

    static constexpr std::uint32_t kErrorNotPlayable = 0xFFFFFF37u; // -0xC9
    static constexpr std::uint32_t kErrorLoad = 0xFFFFFE6Eu;        // -0x192
    static constexpr std::uint32_t kErrorStart = 0xFFFFFED1u;       // -0x12F
    static constexpr std::uint32_t kErrorStop = 0xFFFFFED0u;        // -0x130
    static constexpr std::uint32_t kErrorFree = 0xFFFFFED2u;        // -0x12E
    static constexpr std::uint32_t kErrorStatus = 0xFFFFFED5u;      // -0x12B

    // `iopRam`: the HLE IOP RAM, where the sequence data lives.
    explicit SeSequencer(unsigned maxEntry = kDefaultCount, unsigned players = kDefaultCount,
                         std::span<const std::uint8_t> iopRam = {}, SeEngine::Log log = {});

    // The slot count from SKSESQ's module arguments ("maxentry=").
    static unsigned maxEntryFromArgs(std::string_view args, std::string* warning = nullptr)
    {
        return countFromModuleArgs(args, "maxentry=", "SKSESQ", kDefaultCount, warning);
    }
    // The player count ("maxtrack=").
    static unsigned playersFromArgs(std::string_view args, std::string* warning = nullptr)
    {
        return countFromModuleArgs(args, "maxtrack=", "SKSESQ", kDefaultCount, warning);
    }

    // Module 4 command: kind and the six words from +8. The attach needs SKSOUND's tracks and
    // SKHSYNTH; without them it stops.
    hle::HookOutcome command(std::uint32_t kind, const std::array<std::uint32_t, 6>& a, std::uint32_t& result,
                             Tracks* tracks = nullptr, HardwareSynth* synth = nullptr);

    // One SKSOUND tick of `intervalMicros` for MODSESQ.
    void tick(std::uint32_t intervalMicros) { engine_.tick(intervalMicros); }
    // Where MODSESQ's SE packets go (the synth); without a sink they are counted only.
    void setSink(SeEngine::Sink sink) { engine_.setSink(std::move(sink)); }
    [[nodiscard]] const SeEngine& engine() const noexcept { return engine_; }

    [[nodiscard]] const std::vector<Sequence>& sequences() const noexcept { return sequences_; }
    // The track each player holds, kFreePlayer when free.
    [[nodiscard]] const std::vector<std::uint32_t>& players() const noexcept { return players_; }

private:
    hle::HookOutcome attach(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks,
                            HardwareSynth* synth);
    void play(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks);
    void status(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks);

    std::vector<Sequence> sequences_;
    std::vector<std::uint32_t> players_;
    SeEngine engine_;
};

} // namespace p3fes::sk
