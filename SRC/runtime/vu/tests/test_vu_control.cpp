// VU control register writes from the EE (no game data).
#include "support/test_framework.hpp"

#include "p3fes/vu/vu_control.hpp"

using namespace p3fes;
using ee::Vu0Ctrl;

TEST_CASE("vu: FBRST keeps only the D/T enables and resets clear the VU's VPU-STAT bits")
{
    ee::Vu0State v{};
    v[Vu0Ctrl::VPU_STAT] = 0x0A0A; // stopped-state bits of both units
    CHECK(vu::controlWrite(v, 28, 0x0C0C | vu::fbrst::kReset1));
    CHECK_EQ(v[Vu0Ctrl::FBRST], 0x0C0Cu);
    CHECK_EQ(v[Vu0Ctrl::VPU_STAT], 0x000Au); // VU1 half cleared
    CHECK(vu::controlWrite(v, 28, vu::fbrst::kReset0 | vu::fbrst::kForceBreak0));
    CHECK_EQ(v[Vu0Ctrl::FBRST], 0u);
    CHECK_EQ(v[Vu0Ctrl::VPU_STAT], 0u);
}

TEST_CASE("vu: read-only registers ignore writes; unmodelled actions refuse")
{
    ee::Vu0State v{};
    v[Vu0Ctrl::TPC] = 0x12;
    CHECK(vu::controlWrite(v, 26, 0x99));
    CHECK(vu::controlWrite(v, 29, 0x99));
    CHECK_EQ(v[Vu0Ctrl::TPC], 0x12u);
    CHECK_EQ(v[Vu0Ctrl::VPU_STAT], 0u);
    CHECK(!vu::controlWrite(v, 31, 0)); // CMSAR1 would start VU1
    v[Vu0Ctrl::VPU_STAT] = vu::vpustat::kVu1Running;
    CHECK(!vu::controlWrite(v, 28, vu::fbrst::kForceBreak1));
}
