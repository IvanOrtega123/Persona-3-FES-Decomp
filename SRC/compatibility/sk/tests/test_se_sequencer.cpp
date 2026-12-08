// Standard Kit module 4 (SKSESQ) sequence-data table.
#include "support/test_framework.hpp"

#include "p3fes/sk/se_sequencer.hpp"
#include "p3fes/sk/sound_foundation.hpp"
#include "sq_builder.hpp"

using namespace p3fes;
using hle::HookOutcome;

namespace {
bool sesqReturned(const HookOutcome& o) { return o.action == HookOutcome::Action::Return; }
} // namespace

TEST_CASE("sksesq: maxentry defaults to 4, like SKSESQ")
{
    CHECK_EQ(sk::SeSequencer::maxEntryFromArgs(""), 4u);
    CHECK_EQ(sk::SeSequencer::maxEntryFromArgs("maxentry=16"), 16u);
    std::string warning;
    CHECK_EQ(sk::SeSequencer::maxEntryFromArgs("maxentry=40", &warning), 4u);
    CHECK_EQ(warning, std::string("SKSESQ: invalid maxentry 40, set to default=4"));
}

TEST_CASE("sksesq: sequence-data slots, as the game's boot registers its first sequence")
{
    sk::SeSequencer sq(2);
    std::uint32_t r = 0;
    // The boot's call: kind 0, subcommand 0, slot -1, IOP 0x153240, size 0xF40.
    CHECK(sesqReturned(sq.command(0, {0, 0xFFFFFFFF, 0x153240, 0xF40, 0, 0}, r)));
    CHECK_EQ(r, 0u);
    CHECK_EQ(sq.sequences()[0].flags, 1u);
    CHECK_EQ(sq.sequences()[0].iop, 0x153240u);
    CHECK_EQ(sq.sequences()[0].size, 0xF40u);
    CHECK(sesqReturned(sq.command(0, {0xA, 0xFFFFFFFF, 0x2000, 0x10, 0, 0}, r))); // 0xA does the same
    CHECK_EQ(r, 1u);
    CHECK(sesqReturned(sq.command(0, {0, 0xFFFFFFFF, 0, 0, 0, 0}, r))); // full
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot);
    CHECK(sesqReturned(sq.command(0, {0, 2, 0, 0, 0, 0}, r))); // out of range
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot);
    CHECK(sesqReturned(sq.command(0, {1, 0, 0, 0, 0, 0}, r)));
    CHECK_EQ(r, sk::kErrorUnknown);
    CHECK(sesqReturned(sq.command(4, {}, r)));
    CHECK_EQ(r, sk::kErrorUnknown);
    // The attach needs the track table and SKHSYNTH; kind 1 is not replaced; kind 3 without tracks: -0x65.
    CHECK(!sesqReturned(sq.command(0, {5, 0xFFFFFFFF, 0, 0, 0, 0}, r)));
    CHECK(!sesqReturned(sq.command(1, {}, r)));
    CHECK(sesqReturned(sq.command(3, {}, r)));
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot);
}

TEST_CASE("sksesq: module 4 through SKSOUND's dispatch, with and without SKSESQ loaded")
{
    runtime::GuestMemory mem;
    audio::Libsd sd;
    constexpr std::uint32_t kBuf = 0x100000;
    auto send = [&](sk::SoundFoundation& f, std::uint32_t& result) {
        for (std::uint32_t i = 0; i < 0x40; i += 4) mem.store32(kBuf + i, 0);
        mem.store32(kBuf, 0x04000000);
        mem.store32(kBuf + 12, 0xFFFFFFFF);
        mem.store32(kBuf + 16, 0x153240);
        return f.command(mem, kBuf, 0x40, result);
    };
    std::uint32_t r = 0;
    sk::SoundFoundation loaded(sd);
    loaded.setModuleArgs([](std::string_view file) -> std::optional<std::string> {
        if (file == "SKSESQ.IRX") return std::string("maxtrack=16\0maxentry=16", 23);
        return std::nullopt;
    });
    CHECK(sesqReturned(send(loaded, r)));
    CHECK_EQ(r, 0u);
    CHECK_EQ(loaded.seSequencer()->sequences().size(), 16u);
    sk::SoundFoundation absent(sd);
    absent.setModuleArgs([](std::string_view) { return std::optional<std::string>(); });
    CHECK(sesqReturned(send(absent, r)));
    CHECK_EQ(r, sk::kErrorUnknown);
}

TEST_CASE("sksesq: attaching sequence data to a track, as the game's boot attaches its first one")
{
    const std::vector<std::uint8_t> ram = sqtest::iopWith(sqtest::build({sqtest::Set{0x7F, 0x40, 1000, {sqtest::Seq{}}, {}}}), 0x153240);
    sk::SeSequencer sq(2, 1, ram);
    sk::HardwareSynth hs(2);
    sk::Tracks tracks(2);
    tracks.setFlags(0, 2); // SKHSYNTH's bank attach marked track 0
    std::uint32_t r = 0;
    CHECK(sesqReturned(sq.command(0, {5, 0, 0, 0x40, 0, 0}, r, &tracks, &hs))); // no data in slot 0
    CHECK_EQ(r, sk::SeSequencer::kErrorNoData);
    CHECK(sesqReturned(sq.command(0, {0, 0xFFFFFFFF, 0x153240, 0xF40, 0, 0}, r)));
    // The boot's call: track 0, slot 0 (0x40 left over in the next word).
    CHECK(sesqReturned(sq.command(0, {5, 0, 0, 0x40, 0, 0}, r, &tracks, &hs)));
    CHECK_EQ(r, 0u);
    CHECK_EQ(tracks.flags(0), 3u);
    CHECK_EQ(tracks.entry(0).word4, 0u);
    CHECK_EQ(tracks.entry(0).word8, 0xAu);
    CHECK_EQ(sq.players()[0], 0u);
    CHECK(hs.portSwitches()[0].byte2);
    CHECK(hs.portSwitches()[0].byte3);
    // Track 0 now has bit 0 set; the only player is taken; a track or slot out of range.
    CHECK(sesqReturned(sq.command(0, {5, 0, 0, 0, 0, 0}, r, &tracks, &hs)));
    CHECK_EQ(r, sk::SeSequencer::kErrorTrackBusy);
    CHECK(sesqReturned(sq.command(0, {5, 0xFFFFFFFF, 0, 0, 0, 0}, r, &tracks, &hs)));
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot);
    CHECK(sesqReturned(sq.command(0, {5, 2, 0, 0, 0, 0}, r, &tracks, &hs)));
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot);
    CHECK(sesqReturned(sq.command(0, {5, 1, 2, 0, 0, 0}, r, &tracks, &hs)));
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot);
}
