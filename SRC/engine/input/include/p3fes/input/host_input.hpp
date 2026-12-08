// Host controller and keyboard state, and the interface platform backends implement to deliver it
// (docs/input.md). Nothing here depends on an operating system or input API.
#pragma once

#include <array>
#include <cstdint>

namespace p3fes::input {

// Buttons of a modern gamepad, named by position (Xbox labels in comments). Bit flags.
enum HostButton : std::uint32_t {
    HostSouth = 1u << 0,       // A
    HostEast = 1u << 1,        // B
    HostWest = 1u << 2,        // X
    HostNorth = 1u << 3,       // Y
    HostLeftBumper = 1u << 4,  // LB
    HostRightBumper = 1u << 5, // RB
    HostBack = 1u << 6,        // View / Back
    HostStart = 1u << 7,       // Menu / Start
    HostLeftStick = 1u << 8,   // left stick click
    HostRightStick = 1u << 9,  // right stick click
    HostDpadUp = 1u << 10,
    HostDpadDown = 1u << 11,
    HostDpadLeft = 1u << 12,
    HostDpadRight = 1u << 13,
};

struct HostGamepad {
    bool connected = false;
    std::uint32_t buttons = 0; // HostButton bits
    // Sticks in [-1, 1], +x right, +y DOWN (backends flip APIs whose y points up).
    float leftX = 0, leftY = 0, rightX = 0, rightY = 0;
    // Triggers in [0, 1].
    float leftTrigger = 0, rightTrigger = 0;
};

// The keys the default mapping can use. Backends translate their own key codes to these.
enum class Key : std::uint8_t {
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Digit0, Digit1, Digit2, Digit3, Digit4, Digit5, Digit6, Digit7, Digit8, Digit9,
    Up, Down, Left, Right,
    Enter, Space, Escape, Backspace, Tab, LeftShift, RightShift, LeftControl, RightControl,
    Count
};
inline constexpr std::size_t kKeyCount = static_cast<std::size_t>(Key::Count);

struct HostInputState {
    HostGamepad pad;
    std::array<bool, kKeyCount> keys{}; // true while held (only while the game window has focus)
    [[nodiscard]] bool key(Key k) const noexcept { return keys[static_cast<std::size_t>(k)]; }
};

class InputSource {
public:
    virtual ~InputSource() = default;
    // The state right now. Called once per guest frame.
    [[nodiscard]] virtual HostInputState poll() = 0;
    // A short description of the connected controller for logs ("XInput pad 0", "keyboard only").
    [[nodiscard]] virtual const char* describe() const = 0;
};

} // namespace p3fes::input
