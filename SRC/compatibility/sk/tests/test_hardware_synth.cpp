// Standard Kit module 1 (SKHSYNTH) bank table.
#include "support/test_framework.hpp"

#include "p3fes/sk/hardware_synth.hpp"
#include "p3fes/sk/sound_foundation.hpp"

using namespace p3fes;
using hle::HookOutcome;

namespace {
bool returned(const HookOutcome& o) { return o.action == HookOutcome::Action::Return; }
using std::string_literals::operator""s;
} // namespace

TEST_CASE("skhsynth: maxentry comes from the module arguments like SKHSYNTH reads them")
{
    CHECK_EQ(sk::HardwareSynth::maxEntryFromArgs(""), 8u);
    CHECK_EQ(sk::HardwareSynth::maxEntryFromArgs("maxentry=16"), 16u);
    CHECK_EQ(sk::HardwareSynth::maxEntryFromArgs("other\0maxentry=3"s), 3u);
    CHECK_EQ(sk::HardwareSynth::maxEntryFromArgs("maxentry=x"), 8u);
    std::string warning;
    CHECK_EQ(sk::HardwareSynth::maxEntryFromArgs("maxentry=17", &warning), 8u);
    CHECK(!warning.empty());
}

TEST_CASE("skhsynth: bank table slots, as the game's boot registers its first bank")
{
    sk::HardwareSynth hs(2);
    std::uint32_t r = 0;
    // The boot's call: kind 0, subcommand 3 (header and body), slot -1.
    CHECK(returned(hs.command(0, {3, 0xFFFFFFFF, 0x146220, 0x2860, 0x5010, 0x8C180}, r)));
    CHECK_EQ(r, 0u);
    const auto& b = hs.banks()[0];
    CHECK_EQ(b.flags, 3u);
    CHECK_EQ(b.headerIop, 0x146220u);
    CHECK_EQ(b.headerSize, 0x2860u);
    CHECK_EQ(b.bodySpu, 0x5010u);
    CHECK_EQ(b.bodySize, 0x8C180u);
    CHECK(returned(hs.command(0, {1, 0xFFFFFFFF, 0x1000, 0x20, 0, 0}, r))); // header only, next free slot
    CHECK_EQ(r, 1u);
    CHECK(returned(hs.command(0, {2, 1, 0x9000, 0x40, 0, 0}, r))); // body into slot 1
    CHECK_EQ(hs.banks()[1].flags, 3u);
    CHECK_EQ(hs.banks()[1].bodySpu, 0x9000u);
    CHECK(returned(hs.command(0, {1, 0xFFFFFFFF, 0, 0, 0, 0}, r))); // table full
    CHECK_EQ(r, sk::HardwareSynth::kErrorNoSlot);
    CHECK(returned(hs.command(0, {1, 2, 0, 0, 0, 0}, r))); // slot out of range
    CHECK_EQ(r, sk::HardwareSynth::kErrorNoSlot);
    CHECK(returned(hs.command(0, {4, 0, 0, 0, 0, 0}, r)));
    CHECK_EQ(r, sk::kErrorUnknown);
    CHECK(returned(hs.command(7, {}, r)));
    CHECK_EQ(r, sk::kErrorUnknown);
    // Driving the synthesizer is deferred: stop.
    CHECK(!returned(hs.command(0, {5, 0, 0, 0, 0, 0}, r)));
    CHECK(!returned(hs.command(1, {}, r)));
}

TEST_CASE("skhsynth: module 1 through SKSOUND's dispatch, with and without SKHSYNTH loaded")
{
    runtime::GuestMemory mem;
    audio::Libsd sd;
    constexpr std::uint32_t kBuf = 0x100000;
    auto send = [&](sk::SoundFoundation& f, std::uint32_t& result) {
        for (std::uint32_t i = 0; i < 0x40; i += 4) mem.store32(kBuf + i, 0);
        mem.store32(kBuf, 0x01000000);
        mem.store32(kBuf + 8, 3);
        mem.store32(kBuf + 12, 0xFFFFFFFF);
        return f.command(mem, kBuf, 0x40, result);
    };
    std::uint32_t r = 0;
    sk::SoundFoundation loaded(sd);
    loaded.setHardwareSynthArgs([] { return std::optional<std::string>("maxentry=16"); });
    CHECK(returned(send(loaded, r)));
    CHECK_EQ(r, 0u);
    CHECK_EQ(loaded.hardwareSynth()->banks().size(), 16u);
    sk::SoundFoundation absent(sd);
    absent.setHardwareSynthArgs([] { return std::optional<std::string>(); });
    CHECK(returned(send(absent, r)));
    CHECK_EQ(r, sk::kErrorUnknown);
}
