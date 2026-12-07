// VU control registers reached from the EE with ctc2 (docs/vu-architecture.md, "Control registers").
//
// Covers the registers whose writes have side effects: TPC (26), FBRST (28), VPU-STAT (29) and
// CMSAR1 (31). No VU microprogram runs yet (vcallms and CMSAR1 are not supported), so VPU-STAT
// never shows a VU running and a reset has nothing to stop.
#pragma once

#include "p3fes/ee/ee_state.hpp"

#include <cstdint>

namespace p3fes::vu {

namespace fbrst {
constexpr std::uint32_t kForceBreak0 = 1u << 0, kReset0 = 1u << 1, kDebug0 = 1u << 2, kTrap0 = 1u << 3;
constexpr std::uint32_t kForceBreak1 = 1u << 8, kReset1 = 1u << 9, kDebug1 = 1u << 10, kTrap1 = 1u << 11;
// Only the D-bit and T-bit enables are kept; force break and reset act and read back as 0.
constexpr std::uint32_t kKeptBits = kDebug0 | kTrap0 | kDebug1 | kTrap1;
} // namespace fbrst

namespace vpustat {
constexpr std::uint32_t kVu0Bits = 0x00FFu; // VU0 running/stopped state
constexpr std::uint32_t kVu1Bits = 0xFF00u; // VU1 running/stopped state
constexpr std::uint32_t kVu0Running = 1u << 0, kVu1Running = 1u << 8;
} // namespace vpustat

// Handles a ctc2 write to TPC, FBRST, VPU-STAT or CMSAR1 on the VU0 control-register file.
// Returns false (the instruction stops as unimplemented) for what is not modelled: starting VU1
// through CMSAR1, and a force break while a VU is running.
bool controlWrite(ee::Vu0State& vu0, unsigned reg, std::uint32_t value) noexcept;

} // namespace p3fes::vu
