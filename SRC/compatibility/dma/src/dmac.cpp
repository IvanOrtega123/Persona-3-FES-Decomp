#include "p3fes/dma/dmac.hpp"

namespace p3fes::dma {

runtime::U128 Dmac::read(const runtime::MmioAccess& access)
{
    const std::uint32_t reg = access.paddr & ~0xFu;
    const std::uint32_t shift = (access.paddr & 3u) * 8u;
    std::uint32_t v = 0;
    switch (reg) {
    case kDCtrl: v = ctrl_; break;
    case kDStat: v = stat_; break;
    case kDPcr: v = pcr_; break;
    case kDSqwc: v = sqwc_; break;
    case kDRbsr: v = rbsr_; break;
    case kDRbor: v = rbor_; break;
    case kDStadr: v = stadr_; break;
    default: break;
    }
    return {static_cast<std::uint64_t>(v >> shift), 0};
}

void Dmac::write(const runtime::MmioAccess& access, runtime::U128 value)
{
    if ((access.paddr & 0xFu) != 0 || access.size < 4) {
        // Partial writes to these registers are not documented; keep the whole-register rule
        // only for aligned 32-bit (or wider) stores and ignore the rest visibly (no effect).
        return;
    }
    const auto v = static_cast<std::uint32_t>(value.lo);
    switch (access.paddr) {
    case kDCtrl: ctrl_ = v; break;
    case kDStat:
        stat_ &= ~(v & kStatusBits);
        stat_ ^= v & (kStatusBits << 16);
        break;
    case kDPcr: pcr_ = v; break;
    case kDSqwc: sqwc_ = v; break;
    case kDRbsr: rbsr_ = v; break;
    case kDRbor: rbor_ = v; break;
    case kDStadr: stadr_ = v; break;
    default: break;
    }
}

} // namespace p3fes::dma
