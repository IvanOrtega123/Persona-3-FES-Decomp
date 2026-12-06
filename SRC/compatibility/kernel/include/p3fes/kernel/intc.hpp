// EE interrupt controller (INTC): INTC_STAT and INTC_MASK at physical 0x1000F000 / 0x1000F010.
//
// Behaviour per the EE User's Manual (and ps2tek): STAT bits are set by hardware events and
// cleared by writing 1; MASK bits are toggled by writing 1 (writing 0 leaves them). An interrupt
// line to the CPU (INT0) is asserted while (STAT & MASK) != 0.
//
// Causes (bit numbers): 0 GS, 1 SBUS, 2 VBLANK start, 3 VBLANK end, 4 VIF0, 5 VIF1, 6 VU0, 7 VU1,
// 8 IPU, 9-12 timers 0-3, 13 SFIFO, 14 VU0 watchdog.
#pragma once

#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>

namespace p3fes::kernel {

inline constexpr std::uint32_t kIntcStat = 0x1000F000u;
inline constexpr std::uint32_t kIntcMask = 0x1000F010u;
inline constexpr std::uint32_t kIntcRegionSize = 0x20u;

enum IntcCause : unsigned {
    IntcGs = 0,
    IntcSbus = 1,
    IntcVblankStart = 2,
    IntcVblankEnd = 3,
    IntcVif0 = 4,
    IntcVif1 = 5,
    IntcVu0 = 6,
    IntcVu1 = 7,
    IntcIpu = 8,
    IntcTimer0 = 9,
    IntcTimer1 = 10,
    IntcTimer2 = 11,
    IntcTimer3 = 12,
    IntcSfifo = 13,
    IntcVu0Watchdog = 14,
};

class Intc final : public runtime::MmioDevice {
public:
    [[nodiscard]] const char* name() const noexcept override { return "intc"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    void raise(unsigned cause) noexcept { stat_ |= 1u << cause; }
    [[nodiscard]] std::uint32_t stat() const noexcept { return stat_; }
    [[nodiscard]] std::uint32_t mask() const noexcept { return mask_; }
    [[nodiscard]] std::uint32_t pending() const noexcept { return stat_ & mask_; }
    void acknowledge(unsigned cause) noexcept { stat_ &= ~(1u << cause); }
    // Same effect as a guest write of `bits` to INTC_MASK (toggle).
    void toggleMask(std::uint32_t bits) noexcept { mask_ ^= bits & kValidBits; }

private:
    static constexpr std::uint32_t kValidBits = 0x7FFFu;
    std::uint32_t stat_ = 0;
    std::uint32_t mask_ = 0;
};

} // namespace p3fes::kernel
