#include "p3fes/kernel/intc.hpp"

namespace p3fes::kernel {

runtime::U128 Intc::read(const runtime::MmioAccess& access)
{
    const std::uint32_t reg = access.paddr & ~0xFu;
    const std::uint32_t shift = (access.paddr & 3u) * 8u;
    std::uint32_t v = 0;
    if (reg == kIntcStat) v = stat_;
    else if (reg == kIntcMask) v = mask_;
    return {static_cast<std::uint64_t>(v >> shift), 0};
}

void Intc::write(const runtime::MmioAccess& access, runtime::U128 value)
{
    const std::uint32_t reg = access.paddr & ~0xFu;
    const std::uint32_t shift = (access.paddr & 3u) * 8u;
    const auto bits = static_cast<std::uint32_t>(value.lo << shift) & kValidBits;
    if (reg == kIntcStat) stat_ &= ~bits;
    else if (reg == kIntcMask) mask_ ^= bits;
}

} // namespace p3fes::kernel
