// libsd state model: entry validation, stored values, refusals (synthetic values only).
#include "support/test_framework.hpp"

#include "p3fes/audio/libsd.hpp"

using p3fes::audio::Libsd;

TEST_CASE("libsd: parameters keep what was set and refuse what playback would produce")
{
    Libsd sd;
    std::uint16_t v = 0;
    CHECK(sd.getParam(0x0980, v).has_value()); // never set: power-on value unknown
    CHECK(!sd.setParam(0x0980, 0x3FFF));        // MVOLL core 0
    CHECK(!sd.setParam(0x0800, 0x0FC0));        // MMIX core 0 (no bit 7)
    CHECK(!sd.setParam(0x0201 | (23 << 1), 0x1000)); // PITCH, core 1, voice 23
    CHECK(!sd.getParam(0x0980, v));
    CHECK_EQ(v, 0x3FFFu);
    CHECK(!sd.getParam(0x0800, v));
    CHECK_EQ(v, 0x0FC0u);
    CHECK(sd.setParam(0x0200 | (24 << 1), 0).has_value()); // voice 24 does not exist
    CHECK(sd.setParam(0x0900, 0).has_value());             // core parameter needs bit 7
    CHECK(sd.setParam(0x0880, 0).has_value());             // MMIX takes no bit 7
    CHECK(sd.setParam(0x0500, 0).has_value());             // ENVX is read-only
    CHECK(sd.getParam(0x0500, v).has_value());
    CHECK(sd.getParam(0x1180, v).has_value());             // MVOLXL comes from playback
    CHECK(sd.setParam(0x1300, 0).has_value());             // a switch, not a parameter
}

TEST_CASE("libsd: switches, key on/off bookkeeping, addresses and core attributes")
{
    Libsd sd;
    std::uint32_t w = 0;
    CHECK(!sd.setSwitch(0x1800, 0xFFFFFF));
    CHECK(!sd.getSwitch(0x1800, w));
    CHECK_EQ(w, 0xFFFFFFu);
    CHECK(sd.setSwitch(0x1800, 0x1000000).has_value()); // 25 voices
    CHECK(!sd.setSwitch(0x1501, 0x5));                  // KON core 1
    CHECK(!sd.setSwitch(0x1601, 0x1));                  // KOFF
    CHECK_EQ(sd.keyedOn(1), 0x4u);
    CHECK_EQ(sd.keyedOn(0), 0u);
    CHECK(sd.getSwitch(0x1700, w).has_value()); // ENDX needs playback
    CHECK(sd.setSwitch(0x1702, 0).has_value()); // bad core byte

    CHECK(!sd.setAddr(0x1C00, 0x1FFFF0));
    CHECK(!sd.getAddr(0x1C00, w));
    CHECK_EQ(w, 0x1FFFF0u);
    CHECK(sd.setAddr(0x1C00, Libsd::kSpuRamSize).has_value());
    CHECK(!sd.setAddr(0x2000 | (3 << 1), 0x5010)); // SSA voice 3
    CHECK(sd.setAddr(0x2200, 0).has_value());      // NAX is read-only
    CHECK(sd.getAddr(0x2200, w).has_value());

    std::uint16_t v = 0;
    CHECK(!sd.setCoreAttr(0x2 | 1, 1));
    CHECK(!sd.getCoreAttr(0x3, v));
    CHECK_EQ(v, 1u);
    CHECK(sd.getCoreAttr(0x4, v).has_value());
    CHECK(sd.setCoreAttr(0xC, 0).has_value());
}
