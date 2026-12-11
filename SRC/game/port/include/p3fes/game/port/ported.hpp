// The game code converted from the upstream decompilation (tools/game-port/port_units.py): its units
// and the functions each makes available to guest code.
#pragma once

#include "p3fes/game/port/p3g.hpp"

#include <cstddef>
#include <vector>

namespace p3g {

struct PortedUnit {
    const char* unit; // upstream source path under src/
    const PortedFunction* functions;
    std::size_t count;
};

std::vector<PortedUnit> portedUnits();

} // namespace p3g
