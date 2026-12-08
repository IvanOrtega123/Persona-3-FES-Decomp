// Scripted DualShock 2 button presses for repeatable runs (docs/input.md, "Pad scripts").
//
// Text format, one press per line, `#` starts a comment:
//     <first frame> <last frame> <button>[+<button>...]
// Frames are guest vblanks counted from the start of the run (0 = first vblank); both ends are
// inclusive. Buttons use ds2ButtonFromName names: select l3 r3 start up right down left l2 r2 l1
// r1 triangle circle cross square. Example: `900 905 start` holds Start for six frames.
#pragma once

#include "p3fes/input/dualshock2.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::input {

class PadScript {
public:
    struct Press {
        std::uint64_t first = 0, last = 0;
        std::uint16_t buttons = 0;
    };

    // Parses `text`. On a malformed line, returns false and sets `error` ("line N: ...").
    bool parse(std::string_view text, std::string* error = nullptr);

    // Buttons held at `frame` (OR of every press covering it).
    [[nodiscard]] std::uint16_t buttonsAt(std::uint64_t frame) const noexcept;
    [[nodiscard]] const std::vector<Press>& presses() const noexcept { return presses_; }

private:
    std::vector<Press> presses_;
};

} // namespace p3fes::input
