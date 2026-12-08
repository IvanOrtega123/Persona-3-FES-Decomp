#include "p3fes/input/dualshock2.hpp"
#include "p3fes/input/pad_script.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>

namespace p3fes::input {

namespace {

bool equalsIgnoreCase(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

// Radial deadzone, rescaled so the edge of the deadzone is 0 and full deflection stays 1.
void deadzone(float& x, float& y, float dz)
{
    const float len = std::sqrt(x * x + y * y);
    if (len <= dz || len == 0.0f) {
        x = y = 0.0f;
        return;
    }
    // Each axis is clamped on its own afterwards, so a stick pushed into a corner can still reach
    // both ends like the DualShock 2's square-ish gate.
    const float scale = (len - dz) / (1.0f - dz) / len;
    x = std::clamp(x * scale, -1.0f, 1.0f);
    y = std::clamp(y * scale, -1.0f, 1.0f);
}

std::uint8_t triggerByte(float v) noexcept
{
    const float c = std::clamp(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(c * 255.0f));
}

} // namespace

std::optional<Ds2Button> ds2ButtonFromName(std::string_view name)
{
    static constexpr struct {
        std::string_view name;
        Ds2Button bit;
    } kNames[] = {
        {"select", Ds2Select}, {"l3", Ds2L3}, {"r3", Ds2R3}, {"start", Ds2Start}, {"up", Ds2Up},
        {"right", Ds2Right}, {"down", Ds2Down}, {"left", Ds2Left}, {"l2", Ds2L2}, {"r2", Ds2R2},
        {"l1", Ds2L1}, {"r1", Ds2R1}, {"triangle", Ds2Triangle}, {"circle", Ds2Circle},
        {"cross", Ds2Cross}, {"square", Ds2Square},
    };
    for (const auto& n : kNames)
        if (equalsIgnoreCase(n.name, name)) return n.bit;
    return std::nullopt;
}

std::uint8_t stickByte(float v) noexcept
{
    const float c = std::clamp(v, -1.0f, 1.0f);
    // -1 -> 0x00, 0 -> 0x80, +1 -> 0xFF.
    const long b = c < 0 ? std::lround(128.0f + c * 128.0f) : std::lround(128.0f + c * 127.0f);
    return static_cast<std::uint8_t>(std::clamp<long>(b, 0, 255));
}

void fillPressureFromButtons(Ds2Report& r)
{
    static constexpr std::uint16_t kOrder[12] = {Ds2Right, Ds2Left, Ds2Up, Ds2Down, Ds2Triangle, Ds2Circle,
                                                 Ds2Cross, Ds2Square, Ds2L1, Ds2R1, Ds2L2, Ds2R2};
    for (std::size_t i = 0; i < 12; ++i) {
        const bool down = (r.buttons & kOrder[i]) != 0;
        if (!down) r.pressure[i] = 0;
        else if (i < 10 || r.pressure[i] == 0) r.pressure[i] = 0xFF;
    }
}

Ds2Report mapToDualShock2(const HostInputState& in, const Ds2Mapping& m)
{
    Ds2Report r;
    const HostGamepad& p = in.pad;
    if (p.connected) {
        static constexpr struct {
            std::uint32_t host;
            Ds2Button ds2;
        } kPad[] = {
            {HostSouth, Ds2Cross}, {HostEast, Ds2Circle}, {HostWest, Ds2Square}, {HostNorth, Ds2Triangle},
            {HostLeftBumper, Ds2L1}, {HostRightBumper, Ds2R1}, {HostBack, Ds2Select}, {HostStart, Ds2Start},
            {HostLeftStick, Ds2L3}, {HostRightStick, Ds2R3}, {HostDpadUp, Ds2Up}, {HostDpadDown, Ds2Down},
            {HostDpadLeft, Ds2Left}, {HostDpadRight, Ds2Right},
        };
        for (const auto& b : kPad)
            if (p.buttons & b.host) r.buttons |= b.ds2;
        if (p.leftTrigger >= m.triggerThreshold) {
            r.buttons |= Ds2L2;
            r.pressure[10] = std::max<std::uint8_t>(1, triggerByte(p.leftTrigger));
        }
        if (p.rightTrigger >= m.triggerThreshold) {
            r.buttons |= Ds2R2;
            r.pressure[11] = std::max<std::uint8_t>(1, triggerByte(p.rightTrigger));
        }
        float lx = p.leftX, ly = p.leftY, rx = p.rightX, ry = p.rightY;
        deadzone(lx, ly, m.stickDeadzone);
        deadzone(rx, ry, m.stickDeadzone);
        if (m.invertRightY) ry = -ry;
        r.leftX = stickByte(lx);
        r.leftY = stickByte(ly);
        r.rightX = stickByte(rx);
        r.rightY = stickByte(ry);
    }

    for (const auto& k : m.keys)
        if (in.key(k.key)) r.buttons |= k.button;

    const int kx = (in.key(m.stickRight) ? 1 : 0) - (in.key(m.stickLeft) ? 1 : 0);
    const int ky = (in.key(m.stickDown) ? 1 : 0) - (in.key(m.stickUp) ? 1 : 0);
    if (kx != 0 || ky != 0) {
        // Diagonals keep full length on each axis like a d-pad on a square gate; the stick bytes
        // of a real DualShock 2 reach the corners too.
        if (kx != 0) r.leftX = stickByte(static_cast<float>(kx));
        if (ky != 0) r.leftY = stickByte(static_cast<float>(ky));
    }

    fillPressureFromButtons(r);
    return r;
}

bool PadScript::parse(std::string_view text, std::string* error)
{
    presses_.clear();
    std::size_t lineNo = 0;
    while (!text.empty()) {
        ++lineNo;
        const std::size_t nl = text.find('\n');
        std::string_view line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        if (const std::size_t hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);

        std::vector<std::string_view> fields;
        std::size_t i = 0;
        while (i < line.size()) {
            while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
            const std::size_t start = i;
            while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
            if (i > start) fields.push_back(line.substr(start, i - start));
        }
        if (fields.empty()) continue;

        auto fail = [&](const std::string& why) {
            if (error) *error = "line " + std::to_string(lineNo) + ": " + why;
            presses_.clear();
            return false;
        };
        if (fields.size() != 3) return fail("expected <first frame> <last frame> <buttons>");
        Press p;
        auto number = [](std::string_view s, std::uint64_t& out) {
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
            return ec == std::errc{} && ptr == s.data() + s.size();
        };
        if (!number(fields[0], p.first) || !number(fields[1], p.last)) return fail("frame numbers must be decimal");
        if (p.last < p.first) return fail("last frame is before first frame");
        std::string_view names = fields[2];
        while (!names.empty()) {
            const std::size_t plus = names.find('+');
            const std::string_view name = names.substr(0, plus);
            names = plus == std::string_view::npos ? std::string_view{} : names.substr(plus + 1);
            const auto bit = ds2ButtonFromName(name);
            if (!bit) return fail("unknown button '" + std::string(name) + "'");
            p.buttons |= *bit;
        }
        presses_.push_back(p);
    }
    return true;
}

std::uint16_t PadScript::buttonsAt(std::uint64_t frame) const noexcept
{
    std::uint16_t b = 0;
    for (const auto& p : presses_)
        if (frame >= p.first && frame <= p.last) b |= p.buttons;
    return b;
}

} // namespace p3fes::input
