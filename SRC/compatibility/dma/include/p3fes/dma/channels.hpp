// EE DMA channel transfers (docs/dma.md): channel registers and the transfers themselves for the
// channels whose destinations exist here (VIF1, GIF, fromSPR, toSPR).
//
// Fact (EE User's Manual ch. 5, ps2tek "DMAC"): each channel has CHCR +0x00 (DIR 0, MOD 3:2,
// ASP 5:4, TTE 6, TIE 7, STR 8, TAG 31:16), MADR +0x10, QWC +0x20, TADR +0x30, ASR0 +0x40,
// ASR1 +0x50 and, for the scratchpad channels, SADR +0x80. Addresses are physical; bit 31 of an
// address selects the scratchpad. Normal mode (MOD 0) moves QWC quadwords from MADR. Source chain
// (MOD 1) follows DMAtags: QWC 15:0, PCE 27:26, ID 30:28, IRQ 31, ADDR 62:32 (bit 63 = SPR).
// IDs: 0 refe, 1 cnt, 2 next, 3 ref, 4 refs, 5 call, 6 ret, 7 end. TTE sends the tag's upper
// 64 bits ahead of the data (VIF channels). An IRQ tag with TIE = 1 ends the transfer after its data.
//
// Implementation decisions (stated): a transfer runs to completion inside the CHCR write that
// sets STR (no bus timing, no stall control, D_CTRL.DMAE not checked); then STR clears and the
// channel's D_STAT bit is set. Not modelled (reported through unsupported()): interleave mode,
// destination chain, MFIFO (D_CTRL.MFD), TTE on the GIF channel.
#pragma once

#include "p3fes/dma/dmac.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace p3fes::dma {

// Receiver of a channel's data (the GIF, the VIF1, ...).
class ChannelSink {
public:
    virtual ~ChannelSink() = default;
    virtual void receive(std::span<const runtime::U128> qwords) = 0;
    // Upper 64 bits of a DMAtag sent because CHCR.TTE = 1 (VIF channels).
    virtual void receiveTag(std::uint64_t upper) { (void)upper; }
};

inline constexpr std::uint32_t kChannelBase[10] = {0x10008000u, 0x10009000u, 0x1000A000u, 0x1000B000u, 0x1000B400u,
                                                   0x1000C000u, 0x1000C400u, 0x1000C800u, 0x1000D000u, 0x1000D400u};
inline constexpr std::uint32_t kChannelRegionSize = 0x100u;

struct ChannelRegs {
    std::uint32_t chcr = 0, madr = 0, qwc = 0, tadr = 0, asr0 = 0, asr1 = 0, sadr = 0;
};

// One channel's register block, mapped at kChannelBase[channel]. Only VIF1, GIF, fromSPR and
// toSPR run transfers; the class refuses other channel numbers.
class DmaChannel final : public runtime::MmioDevice {
public:
    DmaChannel(unsigned channel, runtime::GuestMemory& memory, Dmac& dmac, ChannelSink* sink = nullptr);

    [[nodiscard]] const char* name() const noexcept override { return name_; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    [[nodiscard]] const ChannelRegs& regs() const noexcept { return r_; }
    [[nodiscard]] std::uint64_t transfers() const noexcept { return transfers_; }
    [[nodiscard]] std::uint64_t quadwords() const noexcept { return quadwords_; }
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }

private:
    void run();
    bool moveData(std::uint32_t addr, std::uint32_t qwc); // false on an address outside RAM
    runtime::U128 loadQword(std::uint32_t addr, bool& ok) const;
    void note(std::string what);

    unsigned ch_;
    const char* name_;
    runtime::GuestMemory& mem_;
    Dmac& dmac_;
    ChannelSink* sink_;
    ChannelRegs r_;
    std::uint64_t transfers_ = 0;
    std::uint64_t quadwords_ = 0;
    std::optional<std::string> unsupported_;
};

} // namespace p3fes::dma
