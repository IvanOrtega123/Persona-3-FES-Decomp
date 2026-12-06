// HLE of the IOP pad manager (PADMAN.IRX, "new" libpad protocol, servers 0x80000100/0x80000101)
// for the game's EE libpad (docs/iop-hle.md, "Pad").
//
// Protocol and the 256-byte double-buffered pad DMA area (struct pad_data_new) follow ps2sdk
// ee/rpc/pad/src/libpad.c, which is written to be compatible with Sony's library. The EE never
// talks to the controller: it reads whatever the IOP last wrote into the pad area of each opened
// port. This class writes those records once per VBLANK (call vblank()).
//
// Modelled hardware: a DualShock 2 in port 0 slot 0 (digital 0x41 at power-on, analog 0x73 and
// pressure 0x79 on request), nothing in port 1. Buttons and sticks come from setInput(); the
// default is "nothing pressed, sticks centred". Not modelled yet (stated, not faked): actuators
// (the pad reports none, so vibration is never offered), multitap slots, hot-plugging.
#pragma once

#include "p3fes/iop/sif.hpp"

#include <array>
#include <cstdint>

namespace p3fes::iop {

inline constexpr std::uint32_t kServerPad1 = 0x80000100u;
inline constexpr std::uint32_t kServerPad2 = 0x80000101u;

// Host input for one controller. `buttons` is active-high in libpad bit order (PAD_SELECT = 0x0001
// ... PAD_SQUARE = 0x8000); the HLE inverts it to the active-low wire format.
struct PadInput {
    std::uint16_t buttons = 0;
    std::uint8_t rightX = 0x80, rightY = 0x80, leftX = 0x80, leftY = 0x80;
    std::array<std::uint8_t, 12> pressure{}; // right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2
};

class PadManager final : public RpcServer {
public:
    explicit PadManager(std::uint32_t serverId) : id_(serverId) {}
    [[nodiscard]] const char* name() const noexcept override { return id_ == kServerPad1 ? "padman" : "padman-2"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;

    void setInput(const PadInput& input) noexcept { input_ = input; }
    // Writes the next pad record for every opened port (the IOP's per-frame pad DMA).
    void vblank(runtime::GuestMemory& ee);

    [[nodiscard]] std::uint8_t modeId() const noexcept { return modeId_; }

private:
    struct Port {
        bool open = false;
        std::uint32_t area = 0; // EE address of the 2 x 128-byte pad_data_new records
        std::uint32_t frame = 0;
        bool requestPending = false;
    };
    std::uint32_t id_;
    std::array<Port, 2> ports_{};
    std::uint8_t modeId_ = 0x41; // 0x41 digital, 0x73 analog, 0x79 analog + pressure
    bool modeLocked_ = false;
    PadInput input_{};
};

} // namespace p3fes::iop
