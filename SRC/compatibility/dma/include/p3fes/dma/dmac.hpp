// EE DMA controller: global registers D_CTRL..D_STADR at physical 0x1000E000 (docs/dma.md).
//
// What is modelled: register storage and the D_STAT interrupt logic (EE User's Manual, ps2tek):
// bits 0-9 and 13-15 are channel/condition status, set by hardware and cleared by writing 1;
// bits 16-25 and 29-30 are the matching masks, toggled by writing 1. INT1 to the CPU is asserted
// while any status bit has its mask bit set. Channel transfers themselves are NOT modelled yet;
// services that complete a transfer at a high level (SIF HLE) call complete(channel).
#pragma once

#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>

namespace p3fes::dma {

inline constexpr std::uint32_t kDmacBase = 0x1000E000u;
inline constexpr std::uint32_t kDmacRegionSize = 0x70u;
inline constexpr std::uint32_t kDCtrl = 0x1000E000u;
inline constexpr std::uint32_t kDStat = 0x1000E010u;
inline constexpr std::uint32_t kDPcr = 0x1000E020u;
inline constexpr std::uint32_t kDSqwc = 0x1000E030u;
inline constexpr std::uint32_t kDRbsr = 0x1000E040u;
inline constexpr std::uint32_t kDRbor = 0x1000E050u;
inline constexpr std::uint32_t kDStadr = 0x1000E060u;

enum Channel : unsigned {
    ChVif0 = 0,
    ChVif1 = 1,
    ChGif = 2,
    ChFromIpu = 3,
    ChToIpu = 4,
    ChSif0 = 5,
    ChSif1 = 6,
    ChSif2 = 7,
    ChFromSpr = 8,
    ChToSpr = 9,
};

class Dmac final : public runtime::MmioDevice {
public:
    [[nodiscard]] const char* name() const noexcept override { return "dmac"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    // A channel finished a transfer: sets its D_STAT status bit.
    void complete(unsigned channel) noexcept { stat_ |= 1u << channel; }
    [[nodiscard]] std::uint32_t stat() const noexcept { return stat_; }
    [[nodiscard]] std::uint32_t pending() const noexcept { return stat_ & (stat_ >> 16) & kStatusBits; }
    void acknowledge(unsigned channel) noexcept { stat_ &= ~(1u << channel); }
    [[nodiscard]] bool maskEnabled(unsigned channel) const noexcept { return (stat_ >> (16 + channel)) & 1u; }
    void toggleMask(unsigned channel) noexcept { stat_ ^= 1u << (16 + channel); }
    [[nodiscard]] std::uint32_t pcr() const noexcept { return pcr_; }
    // CPCOND0 (bc0t/bc0f): true when every channel selected in D_PCR[9:0] has completed
    // (D_PCR CPC bits; EE User's Manual). Channels not selected count as complete.
    [[nodiscard]] bool cpcond0() const noexcept { return ((~pcr_ | stat_) & 0x3FFu) == 0x3FFu; }

private:
    static constexpr std::uint32_t kStatusBits = 0xE3FFu;
    std::uint32_t ctrl_ = 0;
    std::uint32_t stat_ = 0;
    std::uint32_t pcr_ = 0;
    std::uint32_t sqwc_ = 0;
    std::uint32_t rbsr_ = 0;
    std::uint32_t rbor_ = 0;
    std::uint32_t stadr_ = 0;
};

} // namespace p3fes::dma
