// Host input -> the DualShock 2 report the game reads (docs/input.md).
//
// The PS2 side (button bit order, stick bytes, pressure order) follows ps2sdk libpad.h and the
// pad_data_new layout used by compatibility/iop PadManager; this header repeats only those
// numbers so the engine layer does not depend on the IOP compatibility layer.
#pragma once

#include "p3fes/input/host_input.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace p3fes::input {

// libpad button bits, active-high (PadManager inverts them to the wire format).
enum Ds2Button : std::uint16_t {
    Ds2Select = 0x0001,
    Ds2L3 = 0x0002,
    Ds2R3 = 0x0004,
    Ds2Start = 0x0008,
    Ds2Up = 0x0010,
    Ds2Right = 0x0020,
    Ds2Down = 0x0040,
    Ds2Left = 0x0080,
    Ds2L2 = 0x0100,
    Ds2R2 = 0x0200,
    Ds2L1 = 0x0400,
    Ds2R1 = 0x0800,
    Ds2Triangle = 0x1000,
    Ds2Circle = 0x2000,
    Ds2Cross = 0x4000,
    Ds2Square = 0x8000,
};

// Name ("cross", "start", "l1", "up", ...) -> bit, case-insensitive. Nothing for an unknown name.
std::optional<Ds2Button> ds2ButtonFromName(std::string_view name);

struct Ds2Report {
    std::uint16_t buttons = 0; // Ds2Button bits
    std::uint8_t rightX = 0x80, rightY = 0x80, leftX = 0x80, leftY = 0x80; // 0 left/up, 0xFF right/down
    // Pressure 0..255 in pad_data_new order: right, left, up, down, triangle, circle, cross, square,
    // L1, R1, L2, R2.
    std::array<std::uint8_t, 12> pressure{};
};

// Fills the pressure bytes from the buttons (0xFF pressed, 0 released), except L2/R2, which the
// caller may already have set from analog triggers when the button is pressed.
void fillPressureFromButtons(Ds2Report& r);

struct KeyBinding {
    Key key;
    Ds2Button button;
};

// What host control drives which DualShock 2 control. Defaults (docs/input.md):
//   gamepad: A cross, B circle, X square, Y triangle, LB L1, RB R1, LT L2, RT R2, sticks clicks L3/R3,
//            View select, Menu start, d-pad, both sticks;
//   keyboard: arrows d-pad, W/A/S/D left stick, K cross, L circle, J square, I triangle, Q L1, E R1,
//             1 L2, 3 R2, Z L3, C R3, Enter start, Backspace select.
struct Ds2Mapping {
    std::array<KeyBinding, 16> keys{{
        {Key::Up, Ds2Up}, {Key::Down, Ds2Down}, {Key::Left, Ds2Left}, {Key::Right, Ds2Right},
        {Key::K, Ds2Cross}, {Key::L, Ds2Circle}, {Key::J, Ds2Square}, {Key::I, Ds2Triangle},
        {Key::Q, Ds2L1}, {Key::E, Ds2R1}, {Key::Digit1, Ds2L2}, {Key::Digit3, Ds2R2},
        {Key::Z, Ds2L3}, {Key::C, Ds2R3}, {Key::Enter, Ds2Start}, {Key::Backspace, Ds2Select},
    }};
    Key stickUp = Key::W, stickDown = Key::S, stickLeft = Key::A, stickRight = Key::D;
    float stickDeadzone = 0.20f;    // radial, on each stick
    float triggerThreshold = 0.25f; // L2/R2 count as pressed from here
    bool invertRightY = false;
};

// Combines the gamepad and the keyboard (either can press a button; a held stick key overrides the
// gamepad's left stick on that axis).
Ds2Report mapToDualShock2(const HostInputState& in, const Ds2Mapping& m = {});

// Stick axis in [-1, 1] -> report byte (0x80 centre, 0x00 / 0xFF at the ends).
std::uint8_t stickByte(float v) noexcept;

} // namespace p3fes::input
