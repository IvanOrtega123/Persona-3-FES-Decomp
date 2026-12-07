#include "p3fes/graphics/gs_privileged.hpp"

namespace p3fes::graphics {
namespace {

// Byte lane view of a 64-bit register for accesses narrower than 8 bytes.
std::uint64_t laneRead(std::uint64_t reg, const runtime::MmioAccess& a)
{
    const unsigned shift = (a.paddr & 7u) * 8u;
    const std::uint64_t v = reg >> shift;
    return a.size >= 8 ? v : v & ((std::uint64_t{1} << (a.size * 8u)) - 1u);
}

std::uint64_t laneWrite(std::uint64_t reg, const runtime::MmioAccess& a, std::uint64_t value)
{
    if (a.size >= 8) return value;
    const unsigned shift = (a.paddr & 7u) * 8u;
    const std::uint64_t mask = ((std::uint64_t{1} << (a.size * 8u)) - 1u) << shift;
    return (reg & ~mask) | ((value << shift) & mask);
}

} // namespace

runtime::U128 GsPrivileged::read(const runtime::MmioAccess& a)
{
    const std::uint32_t reg = a.paddr & ~0xFu;
    if ((a.paddr & 0xFu) >= 8) return {0, 0}; // upper half of the 16-byte slot: nothing there
    std::uint64_t v = 0;
    if (reg == kGsCsr) v = csr();
    else if (reg == kGsImr) v = imr_;
    else if (reg == kGsBusDir) v = busDir_;
    else if (reg == kGsSigLblId) v = sigLblId_;
    return {laneRead(v, a), 0};
}

void GsPrivileged::write(const runtime::MmioAccess& a, runtime::U128 value)
{
    const std::uint32_t reg = a.paddr & ~0xFu;
    if ((a.paddr & 0xFu) >= 8) return;
    if (reg == kGsCsr) {
        const std::uint64_t bits = laneWrite(0, a, value.lo);
        events_ &= ~(bits & csr::Events);
        if (bits & csr::Reset) events_ = 0;
    } else if (reg == kGsImr) {
        setImr(laneWrite(imr_, a, value.lo));
    } else if (reg == kGsBusDir) {
        busDir_ = laneWrite(busDir_, a, value.lo);
    } else if (reg == kGsSigLblId) {
        sigLblId_ = laneWrite(sigLblId_, a, value.lo);
    } else if (reg < kGsPrivBase + display_.size() * 0x10u) {
        auto& r = display_[(reg - kGsPrivBase) / 0x10u];
        r = laneWrite(r, a, value.lo);
    }
}

void GsPrivileged::setEvents(std::uint64_t bits)
{
    const std::uint64_t fresh = bits & ~events_;
    events_ |= bits;
    // IMR bit 8 + n masks event n.
    if ((fresh & ~(imr_ >> 8)) & csr::Events) intc_.raise(kernel::IntcGs);
}

void GsPrivileged::setImr(std::uint64_t imr)
{
    imr_ = imr & 0x7F00u;
}

void GsPrivileged::signal(std::uint32_t id, std::uint32_t mask)
{
    const auto sig = static_cast<std::uint32_t>(sigLblId_);
    sigLblId_ = (sigLblId_ & ~std::uint64_t{0xFFFFFFFFu}) | ((sig & ~mask) | (id & mask));
    setEvents(csr::Signal);
}

void GsPrivileged::label(std::uint32_t id, std::uint32_t mask)
{
    const auto lbl = static_cast<std::uint32_t>(sigLblId_ >> 32);
    sigLblId_ = (sigLblId_ & 0xFFFFFFFFu) | (std::uint64_t{(lbl & ~mask) | (id & mask)} << 32);
}

void GsPrivileged::vblankStart()
{
    if (display_[2] & 1u) field_ ^= csr::Field; // SMODE2.INT: interlaced output alternates fields
    setEvents(csr::VsInt);
}

} // namespace p3fes::graphics
