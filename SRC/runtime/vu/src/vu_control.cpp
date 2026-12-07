#include "p3fes/vu/vu_control.hpp"

namespace p3fes::vu {

using ee::Vu0Ctrl;

bool controlWrite(ee::Vu0State& vu0, unsigned reg, std::uint32_t value) noexcept
{
    switch (reg) {
    case static_cast<unsigned>(Vu0Ctrl::TPC):
    case static_cast<unsigned>(Vu0Ctrl::VPU_STAT):
        return true; // read-only from the EE: the write is ignored
    case static_cast<unsigned>(Vu0Ctrl::FBRST): {
        const std::uint32_t stat = vu0[Vu0Ctrl::VPU_STAT];
        if ((value & fbrst::kForceBreak0) && (stat & vpustat::kVu0Running)) return false;
        if ((value & fbrst::kForceBreak1) && (stat & vpustat::kVu1Running)) return false;
        std::uint32_t newStat = stat;
        if (value & fbrst::kReset0) newStat &= ~vpustat::kVu0Bits;
        if (value & fbrst::kReset1) newStat &= ~vpustat::kVu1Bits;
        vu0[Vu0Ctrl::VPU_STAT] = newStat;
        vu0[Vu0Ctrl::FBRST] = value & fbrst::kKeptBits;
        return true;
    }
    case static_cast<unsigned>(Vu0Ctrl::CMSAR1):
        return false; // starts a VU1 microprogram: VU1 is not implemented yet
    default:
        return false;
    }
}

} // namespace p3fes::vu
