// GS privileged registers at physical 0x12000000-0x12001FFF (docs/graphics-compatibility.md).
//
// Fact (GS User's Manual, ps2tek "GS Privileged Registers"): 64-bit registers on a 16-byte
// stride. Display registers PMODE 0x12000000, SMODE1 +0x10, SMODE2 +0x20, SRFSH +0x30, SYNCH1/2
// +0x40/+0x50, SYNCV +0x60, DISPFB1 +0x70, DISPLAY1 +0x80, DISPFB2 +0x90, DISPLAY2 +0xA0, EXTBUF
// +0xB0, EXTDATA +0xC0, EXTWRITE +0xD0, BGCOLOR +0xE0 are write-only; CSR 0x12001000, IMR
// 0x12001010, BUSDIR 0x12001040 and SIGLBLID 0x12001080 are the system registers.
//
// CSR bits: 0 SIGNAL, 1 FINISH, 2 HSINT, 3 VSINT, 4 EDWINT (event flags: writing 1 clears),
// 8 FLUSH, 9 RESET (write), 12 NFIELD, 13 FIELD, 15:14 FIFO, 23:16 REV, 31:24 ID.
// IMR bits 8..12 (SIGMSK, FINISHMSK, HSMSK, VSMSK, EDWMSK) mask the matching event's interrupt;
// an unmasked event raises INTC cause 0 (GS).
//
// Modelled: VSINT is set at every VBLANK start; FIELD alternates at every VBLANK start while
// SMODE2.INT (bit 0) selects interlaced output; RESET clears the event flags; event interrupts
// follow IMR; SIGNAL/FINISH events and SIGLBLID come from GsCore's SIGNAL/FINISH/LABEL writes.
// Decisions: FIFO reads as empty (01): GIF data is consumed as it arrives; REV/ID read as 0 (the
// real values are unknown here). Not modelled (stated, not faked): HSINT, EDWINT, NFIELD and
// FLUSH stay 0. Display registers are stored as
// written; reading one returns 0 (Hypothesis: write-only registers read as 0; unverified).
#pragma once

#include "p3fes/kernel/intc.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <cstdint>

namespace p3fes::graphics {

inline constexpr std::uint32_t kGsPrivBase = 0x12000000u;
inline constexpr std::uint32_t kGsPrivSize = 0x2000u;
inline constexpr std::uint32_t kGsCsr = 0x12001000u;
inline constexpr std::uint32_t kGsImr = 0x12001010u;
inline constexpr std::uint32_t kGsBusDir = 0x12001040u;
inline constexpr std::uint32_t kGsSigLblId = 0x12001080u;

namespace csr {
inline constexpr std::uint64_t Signal = 1u << 0;
inline constexpr std::uint64_t Finish = 1u << 1;
inline constexpr std::uint64_t HsInt = 1u << 2;
inline constexpr std::uint64_t VsInt = 1u << 3;
inline constexpr std::uint64_t EdwInt = 1u << 4;
inline constexpr std::uint64_t Reset = 1u << 9;
inline constexpr std::uint64_t Field = 1u << 13;
inline constexpr std::uint64_t FifoEmpty = 1u << 14;
inline constexpr std::uint64_t Events = Signal | Finish | HsInt | VsInt | EdwInt;
} // namespace csr

class GsPrivileged final : public runtime::MmioDevice {
public:
    explicit GsPrivileged(kernel::Intc& intc) : intc_(intc) {}

    [[nodiscard]] const char* name() const noexcept override { return "gs-privileged"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    // Called by the executor at the start of every VBLANK.
    void vblankStart();
    // GsPutIMR (kernel call) writes IMR as the IMR register would.
    void setImr(std::uint64_t imr);
    // Effects of the SIGNAL, FINISH and LABEL general registers (written by GsCore).
    void signal(std::uint32_t id, std::uint32_t mask);
    void finish() { setEvents(csr::Finish); }
    void label(std::uint32_t id, std::uint32_t mask);

    [[nodiscard]] std::uint64_t csr() const noexcept { return events_ | field_ | csr::FifoEmpty; }
    [[nodiscard]] std::uint64_t imr() const noexcept { return imr_; }
    // Display register as last written, by index (offset / 0x10, 0 PMODE .. 14 BGCOLOR).
    [[nodiscard]] std::uint64_t display(unsigned index) const noexcept { return index < display_.size() ? display_[index] : 0; }

private:
    void setEvents(std::uint64_t bits);

    kernel::Intc& intc_;
    std::array<std::uint64_t, 15> display_{};
    std::uint64_t events_ = 0;
    std::uint64_t field_ = 0;
    std::uint64_t imr_ = 0x7F00; // reset value: every event masked (Hypothesis, as the BIOS leaves it)
    std::uint64_t busDir_ = 0;
    std::uint64_t sigLblId_ = 0;
};

} // namespace p3fes::graphics
