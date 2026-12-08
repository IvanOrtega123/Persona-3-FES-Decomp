#include "p3fes/platform/windows_input.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <chrono>
#include <string>

namespace p3fes::platform {

namespace {

using input::Key;

int virtualKey(Key k)
{
    const auto i = static_cast<int>(k);
    if (k >= Key::A && k <= Key::Z) return 'A' + (i - static_cast<int>(Key::A));
    if (k >= Key::Digit0 && k <= Key::Digit9) return '0' + (i - static_cast<int>(Key::Digit0));
    switch (k) {
    case Key::Up: return VK_UP;
    case Key::Down: return VK_DOWN;
    case Key::Left: return VK_LEFT;
    case Key::Right: return VK_RIGHT;
    case Key::Enter: return VK_RETURN;
    case Key::Space: return VK_SPACE;
    case Key::Escape: return VK_ESCAPE;
    case Key::Backspace: return VK_BACK;
    case Key::Tab: return VK_TAB;
    case Key::LeftShift: return VK_LSHIFT;
    case Key::RightShift: return VK_RSHIFT;
    case Key::LeftControl: return VK_LCONTROL;
    case Key::RightControl: return VK_RCONTROL;
    default: return 0;
    }
}

bool ourWindowHasFocus()
{
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

float axis(SHORT v) { return std::max(-1.0f, static_cast<float>(v) / 32767.0f); }

class WindowsInput final : public input::InputSource {
public:
    input::HostInputState poll() override
    {
        input::HostInputState s;
        pollPad(s.pad);
        if (ourWindowHasFocus())
            for (std::size_t i = 0; i < input::kKeyCount; ++i)
                if (const int vk = virtualKey(static_cast<Key>(i)); vk != 0)
                    s.keys[i] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        return s;
    }

    const char* describe() const override { return description_.c_str(); }

private:
    void pollPad(input::HostGamepad& pad)
    {
        // Probing empty slots is slow (XInput enumerates devices), so look for a new controller at
        // most once a second while none is connected.
        const auto now = std::chrono::steady_clock::now();
        if (user_ < 0) {
            if (now < nextProbe_) return;
            nextProbe_ = now + std::chrono::seconds(1);
            for (DWORD u = 0; u < XUSER_MAX_COUNT; ++u) {
                XINPUT_STATE st{};
                if (XInputGetState(u, &st) == ERROR_SUCCESS) {
                    user_ = static_cast<int>(u);
                    description_ = "XInput controller " + std::to_string(u) + " + keyboard";
                    break;
                }
            }
            if (user_ < 0) return;
        }
        XINPUT_STATE st{};
        if (XInputGetState(static_cast<DWORD>(user_), &st) != ERROR_SUCCESS) {
            user_ = -1;
            description_ = "keyboard (no XInput controller)";
            return;
        }
        const XINPUT_GAMEPAD& g = st.Gamepad;
        pad.connected = true;
        static constexpr struct {
            WORD xi;
            std::uint32_t host;
        } kButtons[] = {
            {XINPUT_GAMEPAD_A, input::HostSouth}, {XINPUT_GAMEPAD_B, input::HostEast},
            {XINPUT_GAMEPAD_X, input::HostWest}, {XINPUT_GAMEPAD_Y, input::HostNorth},
            {XINPUT_GAMEPAD_LEFT_SHOULDER, input::HostLeftBumper}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, input::HostRightBumper},
            {XINPUT_GAMEPAD_BACK, input::HostBack}, {XINPUT_GAMEPAD_START, input::HostStart},
            {XINPUT_GAMEPAD_LEFT_THUMB, input::HostLeftStick}, {XINPUT_GAMEPAD_RIGHT_THUMB, input::HostRightStick},
            {XINPUT_GAMEPAD_DPAD_UP, input::HostDpadUp}, {XINPUT_GAMEPAD_DPAD_DOWN, input::HostDpadDown},
            {XINPUT_GAMEPAD_DPAD_LEFT, input::HostDpadLeft}, {XINPUT_GAMEPAD_DPAD_RIGHT, input::HostDpadRight},
        };
        for (const auto& b : kButtons)
            if (g.wButtons & b.xi) pad.buttons |= b.host;
        pad.leftX = axis(g.sThumbLX);
        pad.leftY = -axis(g.sThumbLY); // XInput y points up
        pad.rightX = axis(g.sThumbRX);
        pad.rightY = -axis(g.sThumbRY);
        pad.leftTrigger = static_cast<float>(g.bLeftTrigger) / 255.0f;
        pad.rightTrigger = static_cast<float>(g.bRightTrigger) / 255.0f;
    }

    int user_ = -1;
    std::chrono::steady_clock::time_point nextProbe_{};
    std::string description_ = "keyboard (no XInput controller)";
};

} // namespace

std::unique_ptr<input::InputSource> openWindowsInput() { return std::make_unique<WindowsInput>(); }

} // namespace p3fes::platform
