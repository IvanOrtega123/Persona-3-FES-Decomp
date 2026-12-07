// IOP side of CRI's remote stream joints (SJRMT 1.03), as CRI_ADXI.IRX implements it
// (docs/cri-adx-replacement.md). An EE remote stream joint mirrors one lane of an IOP stream
// joint through DTX channel 0: in each exchange the IOP hands the EE the chunks waiting on that
// lane, and the EE hands chunks back, which go onto lane 1 (data) of the IOP joint.
//
// Replaced: create (function 0), destroy (1), the u16 setting (2), the channel attachment (3) and
// both directions of the exchange, on native stream joints.
#pragma once

#include "p3fes/cri/dtx.hpp"
#include "p3fes/cri/stream_joint.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace p3fes::cri {

class Sjrmt {
public:
    static constexpr unsigned kChannel = 0;
    static constexpr unsigned kSlots = 32;                     // .bss 0x5190, 0x14 per slot
    static constexpr unsigned kMaxEntries = 0x80;              // per exchange (0x900C)
    static constexpr std::uint32_t kHandleBase = 0x00E10000;   // stand-in, outside IOP RAM
    static constexpr std::uint32_t kHandleStride = 0x14;

    struct Slot {
        bool used = false;
        std::uint16_t tag = 0;           // +2, set by function 2, copied into every entry
        std::uint32_t joint = 0;         // +4, IOP stream joint handle
        std::uint32_t eeId = 0;          // +8, as the EE gave it (not used by the IOP)
        unsigned lane = 1;               // +0xC: 0 when the EE asked for direction 1, else 1
        std::uint32_t eeObject = 0;      // +0x10, copied into every entry
    };

    Sjrmt(DtxServer& dtx, StreamJoints& joints, std::function<void(const std::string&)> log = {});

    [[nodiscard]] bool attached() const noexcept { return attached_; }
    [[nodiscard]] const std::array<Slot, kSlots>& slots() const noexcept { return slots_; }

    // The two directions of the DTX channel 0 exchange (public for tests).
    std::optional<std::string> receive(std::span<const std::uint8_t> data);
    std::optional<std::string> send(std::span<std::uint8_t> reply);

private:
    Slot* slot(std::uint32_t handle);

    DtxServer& dtx_;
    StreamJoints& joints_;
    std::function<void(const std::string&)> log_;
    std::array<Slot, kSlots> slots_{};
    bool attached_ = false;
};

} // namespace p3fes::cri
