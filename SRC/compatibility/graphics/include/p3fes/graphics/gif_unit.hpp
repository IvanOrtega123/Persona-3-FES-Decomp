// GIF unit: the three GIF PATHs feeding one GsCore, the GIF registers at 0x10003000 and the
// receiver of DMA channel 2 (PATH3) (docs/graphics-compatibility.md).
//
// Fact (EE User's Manual ch. 7): GIF_CTRL 0x10003000 (RST bit 0, PSE bit 3), GIF_MODE +0x10,
// GIF_STAT +0x20 (read only). PATH1 = VU1 XGKICK, PATH2 = VIF1 DIRECT/DIRECTHL, PATH3 = GIF DMA.
//
// Decisions (stated): every PATH is processed as soon as data arrives, so no arbitration or IMAGE
// slicing is needed and GIF_STAT reads 0 (idle, no PATH active, FIFO empty). GIF_CTRL.RST resets
// the PATHs' tag state. PSE (pause) is stored, not obeyed (reported if set).
#pragma once

#include "p3fes/dma/channels.hpp"
#include "p3fes/graphics/gif.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <optional>
#include <string>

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
    void receive(std::span<const runtime::U128> qwords) override { paths_[2].consume(qwords); }

    // PATH 1..3.
    [[nodiscard]] GifUnpacker& path(unsigned n) noexcept { return paths_[(n - 1u) % 3u]; }
    [[nodiscard]] GsCore& gs() noexcept { return gs_; }
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }

private:
    GsCore& gs_;
    std::array<GifUnpacker, 3> paths_;
    std::uint32_t ctrl_ = 0, mode_ = 0;
    std::optional<std::string> unsupported_;
};

} // namespace p3fes::graphics
