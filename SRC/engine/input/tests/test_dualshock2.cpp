// Host input -> DualShock 2 report mapping, and pad scripts.
#include "support/test_framework.hpp"

#include "p3fes/input/dualshock2.hpp"
#include "p3fes/input/pad_script.hpp"

using namespace p3fes::input;

TEST_CASE("ds2: nothing held gives no buttons, centred sticks and zero pressure")
{
    const Ds2Report r = mapToDualShock2(HostInputState{});
    CHECK_EQ(r.buttons, 0);
    CHECK_EQ(r.leftX, 0x80);
    CHECK_EQ(r.leftY, 0x80);
    CHECK_EQ(r.rightX, 0x80);
    CHECK_EQ(r.rightY, 0x80);
    for (auto p : r.pressure) CHECK_EQ(p, 0);
}

TEST_CASE("ds2: gamepad face buttons, bumpers, start/back and d-pad map by position")
{
    HostInputState in;
    in.pad.connected = true;
    in.pad.buttons = HostSouth | HostEast | HostWest | HostNorth | HostLeftBumper | HostRightBumper | HostBack |
                     HostStart | HostLeftStick | HostRightStick | HostDpadUp | HostDpadLeft;
    const Ds2Report r = mapToDualShock2(in);
    CHECK_EQ(r.buttons, Ds2Cross | Ds2Circle | Ds2Square | Ds2Triangle | Ds2L1 | Ds2R1 | Ds2Select | Ds2Start |
                            Ds2L3 | Ds2R3 | Ds2Up | Ds2Left);
    // pressure order: right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2
    CHECK_EQ(r.pressure[0], 0);
    CHECK_EQ(r.pressure[1], 0xFF);
    CHECK_EQ(r.pressure[2], 0xFF);
    CHECK_EQ(r.pressure[3], 0);
    for (int i = 4; i < 10; ++i) CHECK_EQ(r.pressure[static_cast<std::size_t>(i)], 0xFF);
    CHECK_EQ(r.pressure[10], 0);
    CHECK_EQ(r.pressure[11], 0);
}

TEST_CASE("ds2: a disconnected gamepad is ignored")
{
    HostInputState in;
    in.pad.buttons = HostSouth;
    in.pad.leftX = 1.0f;
    const Ds2Report r = mapToDualShock2(in);
    CHECK_EQ(r.buttons, 0);
    CHECK_EQ(r.leftX, 0x80);
}

TEST_CASE("ds2: triggers press L2/R2 past the threshold and carry their pressure")
{
    HostInputState in;
    in.pad.connected = true;
    in.pad.leftTrigger = 0.2f; // below 0.25
    in.pad.rightTrigger = 0.5f;
    const Ds2Report r = mapToDualShock2(in);
    CHECK_EQ(r.buttons, Ds2R2);
    CHECK_EQ(r.pressure[10], 0);
    CHECK_EQ(r.pressure[11], 128);
}

TEST_CASE("ds2: sticks use a radial deadzone and reach both ends; +y is down")
{
    CHECK_EQ(stickByte(-1.0f), 0x00);
    CHECK_EQ(stickByte(0.0f), 0x80);
    CHECK_EQ(stickByte(1.0f), 0xFF);
    CHECK_EQ(stickByte(2.0f), 0xFF);

    HostInputState in;
    in.pad.connected = true;
    in.pad.leftX = 0.1f; // inside the 0.2 deadzone
    in.pad.leftY = 0.1f;
    in.pad.rightX = 1.0f; // pushed into the corner: both axes reach their ends
    in.pad.rightY = -1.0f;
    Ds2Report r = mapToDualShock2(in);
    CHECK_EQ(r.leftX, 0x80);
    CHECK_EQ(r.leftY, 0x80);
    CHECK_EQ(r.rightX, 0xFF);
    CHECK_EQ(r.rightY, 0x00);

    Ds2Mapping m;
    m.invertRightY = true;
    r = mapToDualShock2(in, m);
    CHECK_EQ(r.rightY, 0xFF);

    in.pad.rightX = 0.8f; // three quarters of the way from the deadzone edge to full deflection
    in.pad.rightY = 0.0f;
    r = mapToDualShock2(in);
    CHECK_EQ(r.rightX, stickByte(0.75f));
}

TEST_CASE("ds2: keyboard defaults press buttons and drive the left stick, over the gamepad")
{
    HostInputState in;
    in.pad.connected = true;
    in.pad.leftX = -1.0f;
    in.keys[static_cast<std::size_t>(Key::K)] = true;
    in.keys[static_cast<std::size_t>(Key::Enter)] = true;
    in.keys[static_cast<std::size_t>(Key::Right)] = true;
    in.keys[static_cast<std::size_t>(Key::D)] = true;
    in.keys[static_cast<std::size_t>(Key::W)] = true;
    const Ds2Report r = mapToDualShock2(in);
    CHECK_EQ(r.buttons, Ds2Cross | Ds2Start | Ds2Right);
    CHECK_EQ(r.leftX, 0xFF);
    CHECK_EQ(r.leftY, 0x00);
    CHECK_EQ(r.pressure[6], 0xFF); // cross
}

TEST_CASE("ds2: button names")
{
    CHECK(ds2ButtonFromName("Start") == Ds2Start);
    CHECK(ds2ButtonFromName("cross") == Ds2Cross);
    CHECK(ds2ButtonFromName("R2") == Ds2R2);
    CHECK(!ds2ButtonFromName("x").has_value());
}

TEST_CASE("pad script: presses cover inclusive frame ranges and combine")
{
    PadScript s;
    std::string error;
    CHECK(s.parse("# skip the movie\n100 102 start\n101 101 cross+up  # combo\n\n", &error));
    CHECK_EQ(s.presses().size(), 2u);
    CHECK_EQ(s.buttonsAt(99), 0);
    CHECK_EQ(s.buttonsAt(100), Ds2Start);
    CHECK_EQ(s.buttonsAt(101), Ds2Start | Ds2Cross | Ds2Up);
    CHECK_EQ(s.buttonsAt(102), Ds2Start);
    CHECK_EQ(s.buttonsAt(103), 0);
}

TEST_CASE("pad script: malformed lines are rejected with their number")
{
    PadScript s;
    std::string error;
    CHECK(!s.parse("1 2 start\n5 3 cross\n", &error));
    CHECK(error.find("line 2") != std::string::npos);
    CHECK(s.presses().empty());
    CHECK(!s.parse("1 2 jump\n", &error));
    CHECK(error.find("jump") != std::string::npos);
    CHECK(!s.parse("1 start\n", &error));
    CHECK(!s.parse("x 2 start\n", &error));
}
