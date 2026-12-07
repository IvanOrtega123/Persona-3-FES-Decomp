// IOP side of CRI's SJX (SJX 1.09): the game's EE code creates and drives IOP stream joints
// through DTX user functions 0x20-0x2A (CRI_ADXI 0x8AE0-0x8DB8; docs/cri-adx-replacement.md).
//
// Replaced: SJUNI creation (0x22) and every stream joint method (0x23-0x2A) on native joints.
// Not replaced (stop): SJRBF creation (0x20, CRI_ADXI 0x67C8) and SJMEM creation (0x21, 0xB2D8).
#pragma once

#include "p3fes/cri/dtx.hpp"
#include "p3fes/cri/stream_joint.hpp"

#include <functional>
#include <string>

namespace p3fes::cri {

class SjxIop {
public:
    SjxIop(DtxServer& dtx, StreamJoints& joints, std::function<void(const std::string&)> log = {});

private:
    StreamJoints& joints_;
    std::function<void(const std::string&)> log_;
};

} // namespace p3fes::cri
