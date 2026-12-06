// EE timers 0-3: Tn_COUNT / Tn_MODE / Tn_COMP (/ Tn_HOLD for timers 0 and 1) at physical
// 0x10000000 + n * 0x800 (EE User's Manual, ps2tek "EE Timers").
//
// Mode bits: CLKS 1:0 (0 BUSCLK, 1 BUSCLK/16, 2 BUSCLK/256, 3 H-BLANK), GATE 2, GATS 3, GATM 5:4,
// ZRET 6 (clear on reaching COMP), CUE 7 (count enable), CMPE 8 (compare interrupt), OVFE 9
// (overflow interrupt), EQUF 10 and OVFF 11 (flags, write 1 to clear). Counters are 16 bits.
// A flag going from 0 to 1 with its enable bit set raises INTC cause 9 + n.
//
// Time comes from the executor's cycle clock (EE cycles); BUSCLK is EE / 2. The counter value is
// derived from the clock when read, and events are produced by advance(now), so the model is
// exact at clock-edge granularity without per-cycle work.
//
// Not modelled (stated, not faked): gating (GATE=1 stops the run with a clear message through
// unsupported()), the exact H-BLANK rate (PAL 15 625 Hz is used: one H-BLANK every
// kEeCyclesPerHblank EE cycles, a rounded value), and the counting behaviour of ZRET with COMP = 0.
// The ZRET behaviour (count wraps to 0 when it reaches COMP) follows PCSX2 (reference only).
#pragma once

#include "p3fes/kernel/intc.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace p3fes::kernel {

inline constexpr std::uint32_t kTimerBase = 0x10000000u;
inline constexpr std::uint32_t kTimerStride = 0x800u;
inline constexpr std::uint32_t kTimerRegionSize = 0x1840u; // up to T3_COMP + 0x10
inline constexpr std::uint64_t kEeCyclesPerHblank = 18874u; // 294.912 MHz / 15 625 Hz (PAL)

class Timers final : public runtime::MmioDevice {
public:
    Timers(Intc& intc, std::function<std::uint64_t()> clock) : intc_(intc), clock_(std::move(clock)) {}

    [[nodiscard]] const char* name() const noexcept override { return "ee-timers"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    // Produces the flag/interrupt events up to EE cycle `now`. Call before interrupts are checked.
    void advance(std::uint64_t now);
    // Earliest EE cycle at which an enabled interrupt can fire, if any (for idle skipping).
    [[nodiscard]] std::optional<std::uint64_t> nextInterrupt(std::uint64_t now) const;
    // Set when guest code asked for something the model does not support (gating).
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }

    [[nodiscard]] std::uint16_t count(unsigned timer, std::uint64_t now) const;
    [[nodiscard]] std::uint32_t mode(unsigned timer) const noexcept { return t_[timer].mode; }

private:
    struct Timer {
        std::uint32_t mode = 0, comp = 0, hold = 0;
        std::uint16_t baseCount = 0;
        std::uint64_t baseTick = 0;    // timer-clock tick index at the last rebase
        std::uint64_t checkedTick = 0; // events produced up to (and including) this tick
    };
    [[nodiscard]] static std::uint64_t cyclesPerTick(std::uint32_t mode) noexcept;
    [[nodiscard]] static std::uint64_t tickAt(std::uint32_t mode, std::uint64_t now) noexcept;
    [[nodiscard]] std::uint16_t countAtTick(const Timer& t, std::uint64_t tick) const;
    void rebase(unsigned n, std::uint64_t now, std::uint16_t count);
    void flag(unsigned n, std::uint32_t bit, std::uint32_t enable);

    Intc& intc_;
    std::function<std::uint64_t()> clock_;
    std::array<Timer, 4> t_{};
    std::optional<std::string> unsupported_;
};

} // namespace p3fes::kernel
