// Standard Kit module 0 commands against the libsd state (synthetic buffers).
#include "support/test_framework.hpp"

#include "p3fes/sk/sound_foundation.hpp"

using namespace p3fes;
using hle::HookOutcome;

namespace {

constexpr std::uint32_t kBuf = 0x00100000;

struct Rig {
    runtime::GuestMemory mem;
    audio::Libsd sd;
    sk::SoundFoundation skf{sd};
    std::uint32_t result = 0;
    // Buffer as the game builds it: +0 module << 24, +4 kind, +8.. arguments.
    HookOutcome send(std::uint32_t module, std::uint32_t kind, std::initializer_list<std::uint32_t> args)
    {
        for (std::uint32_t i = 0; i < 0x40; i += 4) mem.store32(kBuf + i, 0);
        mem.store32(kBuf, module << 24);
        mem.store32(kBuf + 4, kind);
        std::uint32_t at = kBuf + 8;
        for (const auto v : args) {
            mem.store32(at, v);
            at += 4;
        }
        return skf.command(mem, kBuf, 0x40, result);
    }
};

bool returned(const HookOutcome& o) { return o.action == HookOutcome::Action::Return; }

} // namespace

TEST_CASE("sk: the game's boot settings reach libsd with SKSOUND's scaling")
{
    Rig r;
    std::uint16_t v = 0;
    CHECK(returned(r.send(0, 2, {0, 0x8F, 0})));
    CHECK(!r.sd.getCoreAttr(0xA, v));
    CHECK_EQ(v, 0u);
    CHECK(returned(r.send(0, 2, {3, 0x83, 0x105, 0x3C, 0})));
    CHECK_EQ(r.result, 0u);
    CHECK(r.sd.effectAttr(1).has_value());
    CHECK_EQ(r.sd.effectAttr(1)->mode, 0x105u);
    CHECK_EQ(r.sd.effectAttr(0)->delay, 0x3Cu);
    CHECK(returned(r.send(0, 2, {3, 0x84, 0x3C, 0x7F})));
    CHECK(!r.sd.getParam(0x0B81, v));
    CHECK_EQ(v, static_cast<std::uint16_t>(0x3C * 0x7FFF / 127));
    CHECK(!r.sd.getParam(0x0C80, v));
    CHECK_EQ(v, 0x7FFFu);
    CHECK(returned(r.send(0, 2, {3, 0x82, 1})));
    CHECK(!r.sd.getCoreAttr(0x3, v));
    CHECK_EQ(v, 1u);
    CHECK(returned(r.send(0, 2, {3, 0x80, 0x7F, 0x40})));
    CHECK(!r.sd.getParam(0x0981, v));
    CHECK_EQ(v, 0x3FFFu); // 0x7F * 0x81
    CHECK(!r.sd.getParam(0x0A81, v));
    CHECK_EQ(v, 0x2040u);
    CHECK(returned(r.send(0, 2, {0, 0x81, 1})));
    CHECK(!r.sd.getCoreAttr(0x6, v));
    CHECK_EQ(v, 1u);
}

TEST_CASE("sk: unknown kinds and subcommands answer SKSOUND's error; unreplaced parts stop")
{
    Rig r;
    CHECK(returned(r.send(0, 0, {})));
    CHECK_EQ(r.result, 0u);
    CHECK(returned(r.send(0, 5, {})));
    CHECK_EQ(r.result, sk::kErrorUnknown);
    CHECK(returned(r.send(0, 2, {0, 0x85})));
    CHECK_EQ(r.result, sk::kErrorUnknown);
    CHECK(returned(r.send(0, 3, {0, 1})));
    CHECK_EQ(r.result, sk::kErrorUnknown);
    CHECK(!returned(r.send(0, 3, {0, 0})));   // tick count
    CHECK(!returned(r.send(0, 10, {0, 0})));  // voice transfer
    CHECK(!returned(r.send(0, 2, {0, 1})));   // subcommand 1
    CHECK(!returned(r.send(1, 0, {})));       // SKHSYNTH module
    CHECK(!returned(r.send(0, 2, {3, 0x83, 0x10A, 0, 0}))); // invalid effect mode
}
