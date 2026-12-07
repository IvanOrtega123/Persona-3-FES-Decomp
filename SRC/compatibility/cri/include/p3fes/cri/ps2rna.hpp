// IOP side of CRI's PS2RNA sound output (PS2RNA 1.32), as CRI_ADXI.IRX implements it
// (docs/cri-adx-replacement.md). The IOP functions are DTX user functions 8-0x11.
//
// Replaced so far: the output mode (function 0xB) and the engine initialisation with the base
// sampling frequency (function 0xC). PLACEHOLDER: CRI's IOP engine sets up SPU2 voices and sound
// memory there (0x00001FAC); nothing of that is modelled, no audio is produced.
#pragma once

#include "p3fes/cri/dtx.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace p3fes::cri {

class Ps2rnaIop {
public:
    Ps2rnaIop(DtxServer& dtx, std::function<void(const std::string&)> log = {});

    [[nodiscard]] std::uint32_t outputMode() const noexcept { return mode_; }
    [[nodiscard]] std::uint32_t baseFrequency() const noexcept { return frequency_; }
    [[nodiscard]] unsigned initCount() const noexcept { return inits_; }

private:
    void setMode(std::uint32_t mode);

    std::function<void(const std::string&)> log_;
    std::uint32_t mode_ = 0;      // .data 0xD410, initially 0
    std::uint32_t frequency_ = 0; // .sbss 0xD7F4
    unsigned inits_ = 0;          // .data 0xD40C: the engine initialises once
};

} // namespace p3fes::cri
