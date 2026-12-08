// GIF unit: the three GIF PATHs feeding one GsCore, the GIF registers at 0x10003000 and the
// receiver of DMA channel 2 (PATH3) (docs/graphics-compatibility.md).
//
// Fact (EE User's Manual ch. 7): GIF_CTRL 0x10003000 (RST bit 0, PSE bit 3), GIF_MODE +0x10,
// GIF_STAT +0x20 (read only). PATH1 = VU1 XGKICK, PATH2 = VIF1 DIRECT/DIRECTHL, PATH3 = GIF DMA.
//
// GIF_STAT bits modelled: M3R 0 (GIF_MODE.M3R), M3P 1 (PATH3 masked by VIF1 MSKPATH3), IMT 2
// (GIF_MODE.IMT), PSE 3 (GIF_CTRL.PSE), FQC 28:24 (quadwords in the GIF FIFO: PATH3 data held
// behind a mask, at most 16). The rest read 0 (APATH idle).
// Observed (SLES-55354, func_004D6590): the game masks PATH3 through the VIF1 FIFO, waits for
// GIF_STAT.M3P, starts a GIF chain, waits for FQC != 0, then starts a VIF1 chain that unmasks
// PATH3 at the point in the VIF stream where the texture/packet upload may proceed.
//
// Decisions (stated): every PATH is processed as soon as data arrives, so no arbitration or IMAGE
// slicing is needed. While PATH3 is masked (M3R or M3P) its DMA data is held in order (the real
// GIF stalls the DMA once its 16-quadword FIFO is full; here the DMA completes at once).
// GIF_CTRL.RST resets the PATHs' tag state and drops held data. PSE (pause) is stored, not obeyed
// (reported if set).
//
// Fact (EE User's Manual, VIFcode MSKPATH3): a mask set while PATH3 is transferring takes effect
// at the end of the GIF packet being transferred (the packet ends with the EOP tag's data).
// Observed (SLES-55354, title screen, 2026-12-08): each frame the game holds a GIF chain of 16
// texture packets behind MSKPATH3, then its VIF1 chain repeats "MSKPATH3 0, MSKPATH3 1" with no
// VIFcode in between, each pair followed by the VU1 draws that use one texture. The hardware lets
// exactly one packet through per pair; releasing all 16 at the first unmask overwrote the
// texture pool before the draws read it (font sheet and garbage blocks on the title screen).
// Model (Decision): VIF1 clearing MSKPATH3 only marks held data as running. If VIF1 sets the mask
// again before its next VIFcode other than NOP, PATH3 finishes the packet it started (one packet,
// to its EOP) and keeps the rest held. Any other VIFcode, a GIF_STAT read, a GIF_MODE write or
// new GIF DMA data lets time pass, so everything held goes to the GS (runPath3()).
#pragma once

#include "p3fes/dma/channels.hpp"
#include "p3fes/graphics/gif.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::graphics {

inline constexpr std::uint32_t kGifRegBase = 0x10003000u;
inline constexpr std::uint32_t kGifRegSize = 0x100u;

class GifUnit final : public runtime::MmioDevice, public dma::ChannelSink {
public:
    explicit GifUnit(GsCore& gs) : gs_(gs), paths_{GifUnpacker(gs), GifUnpacker(gs), GifUnpacker(gs)} {}

    [[nodiscard]] const char* name() const noexcept override { return "gif"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    // DMA channel 2 = PATH3.
    void receive(std::span<const runtime::U128> qwords) override;
    // VIF1 MSKPATH3.
    void setPath3MaskedByVif(bool masked);
    // Time passes for PATH3 (a VIFcode other than NOP/MSKPATH3): an unmasked PATH3 sends all it holds.
    void runPath3();
    [[nodiscard]] bool path3Masked() const noexcept { return m3p_ || (mode_ & 1u) != 0; }
    [[nodiscard]] std::size_t path3Held() const noexcept { return held_.size(); }

    // PATH 1..3.
    [[nodiscard]] GifUnpacker& path(unsigned n) noexcept { return paths_[(n - 1u) % 3u]; }
    [[nodiscard]] GsCore& gs() noexcept { return gs_; }
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }

private:
    GsCore& gs_;
    std::array<GifUnpacker, 3> paths_;
    void releasePath3();
    // Sends held data up to the end of the packet in progress (or all of it, if shorter).
    void releaseOnePacket();

    std::uint32_t ctrl_ = 0, mode_ = 0;
    bool m3p_ = false;
    bool running_ = false;      // unmasked with held data that has not gone to the GS yet
    bool finishPacket_ = false; // masked in the middle of a packet whose rest has not arrived
    std::vector<runtime::U128> held_;
    std::optional<std::string> unsupported_;
};

} // namespace p3fes::graphics
