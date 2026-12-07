// IOP side of CRI's PS2RNA sound output (IOPRNA 1.32 over CRI's PSM 1.10 mixer), as
// CRI_ADXI.IRX implements it (docs/cri-adx-replacement.md). The IOP functions are DTX user
// functions 8-0x11; playback commands arrive as command lists on DTX channel 1.
//
// Replaced: engine init (0xC), output mode (0xB), engine set-up and the channel 1 binding (0xA),
// player create/destroy (8/9), every playback command that only changes settings, and the
// per-vblank flush of players that discard their data.
// Playback (docs/audio-output.md): a started player's channels are consumed from lane 1 of their
// stream joints in 0x200-byte blocks (256 16-bit samples), at the player's frequency in guest time,
// the way PSM's mixer (0x30A4) takes its inputs; the PCM goes to a host PcmStream and the chunks go
// back to lane 0. The SPU2 output path (libsd block transfer) is replaced by the host mixer.
// Without an output (PcmOutput::open empty) starting a player stops the run.
#pragma once

#include "p3fes/cri/dtx.hpp"
#include "p3fes/cri/stream_joint.hpp"
#include "p3fes/sound/mixer.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace p3fes::cri {

// Where started players' PCM goes.
struct PcmOutput {
    std::span<const std::uint8_t> iopRam; // the chunks on the joints are IOP RAM addresses
    std::function<std::shared_ptr<sound::PcmStream>(const std::string& name, unsigned channels, std::uint32_t rate)> open;
};

class Ps2rnaIop {
public:
    static constexpr std::int32_t kBlockBytes = 0x200;          // PSM mixer input block (0x30A4)
    static constexpr unsigned kChannel = 1;
    static constexpr unsigned kPlayers = 16;                    // .bss 0xE770, 0x1C per player
    static constexpr unsigned kMaxChannels = 2;                 // joints at +0x10/+0x14; +0x18 is the volume
    static constexpr std::uint32_t kHandleBase = 0x00E20000;    // stand-in, outside IOP RAM
    static constexpr std::uint32_t kHandleStride = 0x1C;

    // Settings as the commands set them. Values are kept as given; what several of them do in the
    // PSM mixer is not known yet (see the document).
    struct Player {
        bool used = false;
        std::uint8_t discard = 0;     // +1, command 8: the vblank tick moves lane 1 data back to lane 0
        std::uint8_t setting2 = 0;    // +2, command 10
        std::uint8_t setting3 = 0;    // +3, command 12
        std::uint32_t maxChannels = 0;// +4
        std::uint32_t channels = 0;   // +8, command 3
        std::uint32_t core = 0;       // PSM core number (< 2)
        std::array<std::uint32_t, kMaxChannels> joints{}; // +0x10
        std::uint32_t volume = 0;     // +0x18, command 5
        // PSM state
        bool playing = false;
        std::uint32_t frequency = 0;  // command 4 (0x2768)
        std::array<std::uint32_t, kMaxChannels> channelVolume{0xFF, 0xFF}; // 0x2998
        std::uint32_t outputSetting = 0; // 0x2C38
        std::array<std::uint32_t, 2> command9{};  // 0x2A24 arguments
        std::uint32_t command13 = 0;  // 0x2ACC argument
        // Native playback
        std::shared_ptr<sound::PcmStream> stream;
        double owed = 0;              // samples due at `frequency` and not taken yet
        double last = -1;             // guest seconds of the previous tick
        std::uint64_t blocks = 0;     // blocks played
        std::uint64_t starved = 0;    // blocks due with no data on any channel
    };

    Ps2rnaIop(DtxServer& dtx, StreamJoints& joints, std::function<void(const std::string&)> log = {},
              PcmOutput output = {});

    // Once per vblank (end), at guest time `seconds`: playing players take the blocks that are due;
    // then (CRI's IOP main thread) discarding players give their data back.
    std::optional<std::string> vblank(double seconds = 0);

    [[nodiscard]] std::uint32_t outputMode() const noexcept { return mode_; }
    [[nodiscard]] std::uint32_t baseFrequency() const noexcept { return frequency_; }
    [[nodiscard]] unsigned initCount() const noexcept { return inits_; }
    [[nodiscard]] bool engineSetUp() const noexcept { return setUp_; }
    [[nodiscard]] const std::array<Player, kPlayers>& players() const noexcept { return players_; }

    // DTX channel 1, receive direction (public for tests).
    std::optional<std::string> commands(std::span<const std::uint8_t> data);

private:
    void setMode(std::uint32_t mode);
    Player* player(std::uint32_t handle);
    void log(const std::string& line) const;
    std::optional<std::string> start(Player& p, std::uint32_t handle);
    void applyVolume(Player& p) const;
    std::optional<std::string> play(Player& p, double seconds);

    DtxServer& dtx_;
    StreamJoints& joints_;
    std::function<void(const std::string&)> log_;
    PcmOutput output_;
    std::uint32_t mode_ = 0;      // .data 0xD410, initially 0
    std::uint32_t frequency_ = 0; // .sbss 0xD7F4
    unsigned inits_ = 0;          // .data 0xD40C: the engine initialises once
    bool setUp_ = false;
    std::array<std::uint32_t, 3> setUpArgs_{}; // 0xD800, 0xD804, 0xD810
    std::uint8_t global11_ = 0;   // .sdata 0xD308, command 11
    std::array<Player, kPlayers> players_{};
};

} // namespace p3fes::cri
