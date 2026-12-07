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
// Implemented natively: the bank table (bookkeeping only). PLACEHOLDER: subcommand 5 (attach a
// bank to a MODHSYN synthesizer port) and kinds 1-3 drive the synthesizer; they stop the run with
// their arguments, since audio is deferred (owner, 2026-12-07).
#pragma once

#include "p3fes/hle/function_hooks.hpp"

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

    struct Bank {
        std::uint32_t flags = 0, headerIop = 0, bodySpu = 0, headerSize = 0, bodySize = 0;
    };

    explicit HardwareSynth(unsigned maxEntry = kDefaultMaxEntry);

    // The slot count SKHSYNTH takes from its module arguments (NUL-separated, argv[1..]): each
    // argument starting with "maxentry=" followed by a digit is read as a decimal number; values
    // outside 1-16 fall back to 8 (SKHSYNTH 0x0054-0x00D8). `warning` receives the module's
    // complaint about an invalid value.
    static unsigned maxEntryFromArgs(std::string_view args, std::string* warning = nullptr);

    // Module 1 command: kind and the six words from +8.
    hle::HookOutcome command(std::uint32_t kind, const std::array<std::uint32_t, 6>& a, std::uint32_t& result);

    [[nodiscard]] const std::vector<Bank>& banks() const noexcept { return banks_; }

private:
    hle::HookOutcome bank(const std::array<std::uint32_t, 6>& a, std::uint32_t& result);

    std::vector<Bank> banks_;
};

} // namespace p3fes::sk
