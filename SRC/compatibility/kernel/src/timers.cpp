#include "p3fes/kernel/timers.hpp"

#include <algorithm>

namespace p3fes::kernel {
namespace {

constexpr std::uint32_t kClks = 0x3u, kGate = 0x4u, kZret = 0x40u, kCue = 0x80u, kCmpe = 0x100u, kOvfe = 0x200u,
                        kEquf = 0x400u, kOvff = 0x800u;

} // namespace

std::uint64_t Timers::cyclesPerTick(std::uint32_t mode) noexcept
{
    switch (mode & kClks) {
    case 0: return 2;   // BUSCLK = EE clock / 2
    case 1: return 32;  // BUSCLK / 16
    case 2: return 512; // BUSCLK / 256
    default: return kEeCyclesPerHblank;
    }
}

std::uint64_t Timers::tickAt(std::uint32_t mode, std::uint64_t now) noexcept
{
    return now / cyclesPerTick(mode);
}

std::uint16_t Timers::countAtTick(const Timer& t, std::uint64_t tick) const
{
    if ((t.mode & kCue) == 0 || tick <= t.baseTick) return t.baseCount;
    const std::uint64_t raw = t.baseCount + (tick - t.baseTick);
    if ((t.mode & kZret) != 0 && t.comp != 0 && t.baseCount < t.comp) return static_cast<std::uint16_t>(raw % t.comp);
    return static_cast<std::uint16_t>(raw & 0xFFFFu);
}

std::uint16_t Timers::count(unsigned timer, std::uint64_t now) const
{
    const auto& t = t_[timer];
    return countAtTick(t, tickAt(t.mode, now));
}

void Timers::rebase(unsigned n, std::uint64_t now, std::uint16_t count)
{
    auto& t = t_[n];
    t.baseCount = count;
    t.baseTick = t.checkedTick = tickAt(t.mode, now);
}

void Timers::flag(unsigned n, std::uint32_t bit, std::uint32_t enable)
{
    auto& t = t_[n];
    if ((t.mode & bit) != 0) return; // already set: no new interrupt until the guest clears it
    t.mode |= bit;
    if ((t.mode & enable) != 0) intc_.raise(IntcTimer0 + n);
}

void Timers::advance(std::uint64_t now)
{
    for (unsigned n = 0; n < 4; ++n) {
        auto& t = t_[n];
        if ((t.mode & kCue) == 0) continue;
        const std::uint64_t tickNow = tickAt(t.mode, now);
        if (tickNow <= t.checkedTick) continue;
        const std::uint64_t u = t.baseCount + (t.checkedTick - t.baseTick); // unwrapped count at checkedTick
        if ((t.mode & kZret) != 0) {
            if (t.comp == 0 || t.baseCount >= t.comp) {
                if (!unsupported_)
                    unsupported_ = "timer " + std::to_string(n) + ": ZRET with COMP = 0 or COUNT above COMP is not modelled";
            } else if (t.checkedTick + (t.comp - u % t.comp) <= tickNow) {
                flag(n, kEquf, kCmpe);
            }
        } else {
            std::uint64_t toEqual = (t.comp - u) & 0xFFFFu;
            if (toEqual == 0) toEqual = 0x10000u;
            if (t.checkedTick + toEqual <= tickNow) flag(n, kEquf, kCmpe);
            const std::uint64_t toOverflow = 0x10000u - (u & 0xFFFFu);
            if (t.checkedTick + toOverflow <= tickNow) flag(n, kOvff, kOvfe);
        }
        t.checkedTick = tickNow;
    }
}

std::optional<std::uint64_t> Timers::nextInterrupt(std::uint64_t now) const
{
    std::optional<std::uint64_t> best;
    auto consider = [&](std::uint64_t cycle) { best = best ? std::min(*best, cycle) : cycle; };
    for (unsigned n = 0; n < 4; ++n) {
        const auto& t = t_[n];
        if ((t.mode & kCue) == 0) continue;
        const bool cmp = (t.mode & kCmpe) != 0 && (t.mode & kEquf) == 0;
        const bool ovf = (t.mode & kOvfe) != 0 && (t.mode & kOvff) == 0;
        if (!cmp && !ovf) continue;
        const std::uint64_t per = cyclesPerTick(t.mode);
        const std::uint64_t tick = std::max(t.checkedTick, tickAt(t.mode, now));
        const std::uint64_t u = t.baseCount + (tick - t.baseTick);
        if ((t.mode & kZret) != 0) {
            if (cmp && t.comp != 0 && t.baseCount < t.comp) consider((tick + (t.comp - u % t.comp)) * per);
            continue;
        }
        if (cmp) {
            std::uint64_t d = (t.comp - u) & 0xFFFFu;
            if (d == 0) d = 0x10000u;
            consider((tick + d) * per);
        }
        if (ovf) consider((tick + (0x10000u - (u & 0xFFFFu))) * per);
    }
    return best;
}

runtime::U128 Timers::read(const runtime::MmioAccess& a)
{
    const std::uint64_t now = clock_();
    advance(now);
    const std::uint32_t off = a.paddr - kTimerBase;
    const unsigned n = off / kTimerStride;
    std::uint32_t v = 0;
    if (n < 4) {
        switch ((off % kTimerStride) & ~0xFu) {
        case 0x00: v = count(n, now); break;
        case 0x10: v = t_[n].mode; break;
        case 0x20: v = t_[n].comp; break;
        case 0x30: v = n < 2 ? t_[n].hold : 0; break;
        default: break;
        }
    }
    return {static_cast<std::uint64_t>(v >> ((a.paddr & 3u) * 8u)), 0};
}

void Timers::write(const runtime::MmioAccess& a, runtime::U128 value)
{
    const std::uint64_t now = clock_();
    advance(now);
    const std::uint32_t off = a.paddr - kTimerBase;
    const unsigned n = off / kTimerStride;
    if (n >= 4) return;
    const auto v = static_cast<std::uint32_t>(value.lo);
    auto& t = t_[n];
    switch ((off % kTimerStride) & ~0xFu) {
    case 0x00: rebase(n, now, static_cast<std::uint16_t>(v)); break;
    case 0x10: {
        const std::uint16_t c = count(n, now);
        // Bits 0-9 are written; EQUF/OVFF are cleared by writing 1 and kept otherwise.
        t.mode = (v & 0x3FFu) | (t.mode & (kEquf | kOvff) & ~(v & (kEquf | kOvff)));
        if ((t.mode & kGate) != 0 && !unsupported_)
            unsupported_ = "timer " + std::to_string(n) + ": gate mode (GATE=1) is not modelled";
        rebase(n, now, c);
        break;
    }
    case 0x20:
        t.comp = v & 0xFFFFu;
        t.checkedTick = std::max(t.checkedTick, tickAt(t.mode, now));
        break;
    case 0x30:
        if (n < 2) t.hold = v & 0xFFFFu;
        break;
    default: break;
    }
}

} // namespace p3fes::kernel
