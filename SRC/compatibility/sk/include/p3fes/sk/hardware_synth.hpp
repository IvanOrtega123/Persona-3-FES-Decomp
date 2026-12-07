// Standard Kit module 1, served by SKHSYNTH.IRX ("Standard Kit / Hardware Synthesizer",
// docs/sound-replacement.md). Offsets are in SKHSYNTH's .text.
//
// Fact: SKHSYNTH registers its command handler 0x1310 for module 1 through SKSOUND export 17.
// The handler dispatches on the kind at +4 with arguments from +8: kind 0 -> 0x0820 (six
// arguments), 1 -> 0x0C5C, 2 -> 0x0E90, 3 -> 0x119C; other kinds return -0x136.
//
// Kind 0 manages the sound-bank table: `maxentry` slots of 0x14 bytes {+0 flags (bit 0 header set,
// bit 1 body set), +4 header IOP address, +8 body SPU address, +0xC header size, +0x10 body size}.
// Subcommand (first argument) 1 sets the header, 2 the body, 3 both; the second argument is the
// slot, -1 meaning the first slot whose flags & 3 are 0. A full table or a slot >= maxentry
// returns -0x65; otherwise the slot number. An explicit slot is overwritten without a check, as in
// SKHSYNTH. Subcommands 0, 4 and >= 6 return -0x136.
//
// Subcommand 5 (0x0ACC) attaches a bank to a synthesizer port; ports are SKSOUND tracks
// (tracks.hpp). Arguments: track (-1 = the first track not in use; none free or track >= count:
// -0x65), bank slot (>= maxentry: -0x65; a bank without both header and body: -0xC9), and a value
// that must be below 16 as a signed number (else -0x66; its meaning is Unknown). SKHSYNTH then
// calls MODHSYN export 6 with (its work area, track, body SPU address, header IOP address, value);
// a non-zero result prints a message and returns -0x192. On success it marks the track in use
// (SKSOUND export 9: old flags | 2) and returns the track.
//
// Implemented natively: the bank table and the attach bookkeeping. PLACEHOLDER: MODHSYN is not
// modelled, so the attach assumes MODHSYN export 6 succeeds (Hypothesis: a bank the game built
// itself is accepted) and records the attachment without reading the bank header. Kinds 1-3 drive
// the synthesizer and stop the run with their arguments, since audio is deferred (owner,
// 2026-12-07).
#pragma once

#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/sk/tracks.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::sk {

class HardwareSynth {
public:
    static constexpr unsigned kDefaultMaxEntry = 8; // SKHSYNTH 0x0014
    static constexpr std::uint32_t kErrorNoSlot = 0xFFFFFF9Bu; // -0x65
    static constexpr std::uint32_t kErrorBadValue = 0xFFFFFF9Au; // -0x66
    static constexpr std::uint32_t kErrorBankIncomplete = 0xFFFFFF37u; // -0xC9

    struct Bank {
        std::uint32_t flags = 0, headerIop = 0, bodySpu = 0, headerSize = 0, bodySize = 0;
    };

    // A bank attached to a port (track) by subcommand 5.
    struct Attachment {
        bool attached = false;
        std::uint32_t bank = 0, value = 0;
    };

    explicit HardwareSynth(unsigned maxEntry = kDefaultMaxEntry);

    // The slot count SKHSYNTH takes from its module arguments ("maxentry=", SKHSYNTH 0x0054-0x00D8).
    static unsigned maxEntryFromArgs(std::string_view args, std::string* warning = nullptr)
    {
        return countFromModuleArgs(args, "maxentry=", "SKHSYNTH", warning);
    }

    // Module 1 command: kind and the six words from +8. `tracks` is SKSOUND's track table; without
    // it, subcommand 5 stops.
    hle::HookOutcome command(std::uint32_t kind, const std::array<std::uint32_t, 6>& a, std::uint32_t& result,
                             Tracks* tracks = nullptr);

    [[nodiscard]] const std::vector<Bank>& banks() const noexcept { return banks_; }
    // Indexed by track; empty until the first attach.
    [[nodiscard]] const std::vector<Attachment>& attachments() const noexcept { return attachments_; }

private:
    hle::HookOutcome bank(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks);
    hle::HookOutcome attach(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks);

    std::vector<Bank> banks_;
    std::vector<Attachment> attachments_;
};

} // namespace p3fes::sk
