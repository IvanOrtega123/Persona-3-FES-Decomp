// MODSESQ model: sequence selection, timing and the messages it sends to the synth.
#include "support/test_framework.hpp"

#include "p3fes/sk/se_engine.hpp"
#include "p3fes/sk/se_sequencer.hpp"
#include "p3fes/sk/sound_foundation.hpp"
#include "sq_builder.hpp"

using namespace p3fes;

namespace {

constexpr std::uint32_t kAddr = 0x153240;
constexpr std::uint32_t kTick = 0x1047; // 4167 us

std::uint32_t ownId(unsigned port, unsigned player, unsigned id)
{
    return 0xF1000000u | (id << 16) | (player << 8) | port;
}

// Set 0: seq 0 = note on at 0, note off at 10 ms, end at 15 ms; seq 1 = a two-jump loop.
std::vector<sqtest::Set> sets()
{
    sqtest::Set s;
    s.seqs.push_back({0x7F, 0x40, 1000, {0x00, 0x90, 0x01, 0x02, 0x7F, 0x0A, 0xA0, 0x01, 0x02, 0x00, 0x05, 0xFF}});
    // 0: delta 0; 1: C0 00 {loop 3, offset 0x10 + 0 = the first delta, count 2}; delta 1; note; delta 1; FF
    s.seqs.push_back({0x7F, 0x40, 1000, {0x00, 0xB0, 0x05, 0x06, 0x02, 0x01, 0xC0, 0x00, 0x03, 0x10, 0x00, 0x02, 0x01, 0xFF}});
    return {s};
}

struct Rig {
    std::vector<std::uint8_t> ram = sqtest::iopWith(sqtest::build(sets()), kAddr);
    sk::SeEngine engine{1, ram};
    std::vector<sk::SeMessage> out;
    Rig()
    {
        engine.setSink([this](const sk::SeMessage& m) { out.push_back(m); });
        CHECK_EQ(engine.load(0, kAddr), 0);
        engine.instance(0).port = 0; // as SKSESQ's attach sets it
    }
};

} // namespace

TEST_CASE("modsesq: a load needs the SCEI Vers, Sequ and SeSq chunks")
{
    std::vector<std::uint8_t> ram(0x1000, 0);
    sk::SeEngine e(1, ram);
    CHECK_EQ(e.load(0, 0x100), -1);
    CHECK_EQ(e.load(1, 0x100), -1); // no such player
    CHECK_EQ(e.select(0, 0, 0), -1);
}

TEST_CASE("modsesq: selecting hands out ids round robin from 1 and checks set and sequence")
{
    Rig r;
    CHECK_EQ(r.engine.select(0, 0, 0), 1);
    CHECK_EQ(r.engine.select(0, 0, 1), 2);
    CHECK_EQ(r.engine.select(0, 1, 0), -1); // set beyond the table
    CHECK_EQ(r.engine.select(0, 0, 2), -1); // sequence beyond the set
    CHECK_EQ(r.engine.instance(0).allocated, 0x6u);
    // A failed select still moved the round robin (0x223C stores it first).
    CHECK_EQ(r.engine.select(0, 0, 0), 5);
    CHECK_EQ(r.engine.release(0, 5), 0);
    CHECK_EQ(r.engine.release(0, 5), -1);
}

TEST_CASE("modsesq: a sequence plays at 1 ms per tick of tempo 1000 and frees itself at its end")
{
    Rig r;
    const auto id = static_cast<std::uint32_t>(r.engine.select(0, 0, 0));
    CHECK_EQ(r.engine.control(0, id, 0x101), 0);
    CHECK_EQ(r.engine.instance(0).states[id].tickLength, 128000u);
    r.engine.tick(kTick); // time 0..4: the note on
    CHECK_EQ(r.out.size(), 1u);
    CHECK_EQ(r.out[0].id, ownId(0, 0, id));
    CHECK(r.out[0].bytes == std::vector<std::uint8_t>({0x90, 0x01, 0x02, 0x7F, 0x40, 0x00, 0x00}));
    r.engine.tick(kTick); // up to 8
    CHECK_EQ(r.out.size(), 1u);
    r.engine.tick(kTick); // up to 12: the note off (velocity 0)
    CHECK_EQ(r.out.size(), 2u);
    CHECK(r.out[1].bytes == std::vector<std::uint8_t>({0xA0, 0x01, 0x02, 0x00, 0x40, 0x00, 0x00}));
    CHECK((r.engine.instance(0).allocated & (1u << id)) != 0);
    r.engine.tick(kTick); // up to 16: 0xFF ends it, no silencing message, freed (mode 0x100)
    CHECK_EQ(r.out.size(), 2u);
    CHECK_EQ(r.engine.instance(0).allocated, 0u);
    CHECK_EQ(r.engine.instance(0).playing, 0u);
    CHECK_EQ(r.engine.instance(0).flags & 2u, 0u);
}

TEST_CASE("modsesq: a loop jumps its count of times; stopping sends C0 1F for the state")
{
    Rig r;
    const auto id = static_cast<std::uint32_t>(r.engine.select(0, 0, 1));
    CHECK_EQ(r.engine.control(0, id, 1), 0);
    for (int i = 0; i < 4; ++i) r.engine.tick(kTick);
    // The control change plays three times: once, then after each of the two jumps.
    unsigned controls = 0;
    for (const auto& m : r.out)
        if (m.bytes[0] == 0xB0) {
            ++controls;
            CHECK_EQ(m.bytes.size(), 4u);
        }
    CHECK_EQ(controls, 3u);
    // Mode 1 (no 0x100): ended but kept; a second start rewinds it.
    CHECK_EQ(r.engine.instance(0).allocated, 1u << id);
    CHECK_EQ(r.engine.control(0, id, 1), 0);
    r.out.clear();
    CHECK_EQ(r.engine.control(0, id, 0), 0);
    CHECK_EQ(r.out.size(), 1u);
    CHECK(r.out[0].bytes == std::vector<std::uint8_t>({0xC0, 0x1F}));
    CHECK_EQ(r.out[0].id, ownId(0, 0, id));
    CHECK_EQ(r.engine.release(0, id), 0);
}

TEST_CASE("modsesq: velocity scales by every volume over 127 squared, pan adds the offsets")
{
    sqtest::Set s;
    s.vol = 0x40;
    s.pan = 0x50;
    s.seqs.push_back({0x7F, 0x30, 1000, {0x00, 0x90, 0x01, 0x02, 0x64, 0x00, 0xFF}});
    std::vector<std::uint8_t> ram = sqtest::iopWith(sqtest::build({s}), kAddr);
    sk::SeEngine e(1, ram);
    std::vector<sk::SeMessage> out;
    e.setSink([&](const sk::SeMessage& m) { out.push_back(m); });
    CHECK_EQ(e.load(0, kAddr), 0);
    e.instance(0).port = 0;
    const auto id = static_cast<std::uint32_t>(e.select(0, 0, 0));
    CHECK_EQ(e.control(0, id, 0x101), 0);
    e.tick(kTick);
    CHECK_EQ(out.size(), 1u);
    // 100 * 127 * 127 / 16129 = 100; 100 * 0x40 * 0x7F / 16129 = 50
    CHECK_EQ(out[0].bytes[3], 50u);
    // 0x40 + 0x40 + 0x40 + 0x50 + 0x30 - 0x100 = 0x40
    CHECK_EQ(out[0].bytes[4], 0x40u);
}

TEST_CASE("sksesq: kind 2 plays and stops a sequence on the attached track, as the title screen does")
{
    std::vector<std::uint8_t> ram = sqtest::iopWith(sqtest::build(sets()), kAddr);
    sk::SeSequencer sq(2, 1, ram);
    sk::HardwareSynth hs(2);
    sk::Tracks tracks(2);
    tracks.setFlags(0, 2);
    std::uint32_t r = 0;
    // Before the attach: the track is not playable.
    CHECK(sq.command(2, {0, 0, 0xA, 0, 1, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::SeSequencer::kErrorNotPlayable);
    CHECK(sq.command(0, {0, 0xFFFFFFFF, kAddr, 0x200, 0, 0}, r).action == hle::HookOutcome::Action::Return);
    CHECK(sq.command(0, {5, 0, 0, 0, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 0u);
    CHECK_EQ(sq.engine().instance(0).port, 0u);
    // Start's call: track 0, play, tag 0xA, set 0, sequence 1.
    CHECK(sq.command(2, {0, 0, 0xA, 0, 1, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 1u);
    CHECK_EQ(tracks.flags(0), 3u | 0x80010u);
    // Wrong tag: 0, nothing done. Unknown subcommand: -0x136. Missing sequence: -0x66.
    CHECK(sq.command(2, {0, 0, 0xB, 0, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 0u);
    CHECK(sq.command(2, {0, 1, 0xA, 0, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::kErrorUnknown);
    CHECK(sq.command(2, {0, 0, 0xA, 3, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::SeSequencer::kErrorSynth);
    // Subcommand 7 keeps the state; subcommand 2 stops and frees it.
    CHECK(sq.command(2, {0, 7, 0xA, 0, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    const std::uint32_t kept = r;
    CHECK(sq.command(2, {0, 2, 0xA, kept, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 0u);
    CHECK_EQ(sq.engine().instance(0).allocated & (1u << kept), 0u);
    // Stopping it again: export 9 has no such state.
    CHECK(sq.command(2, {0, 2, 0xA, kept, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::SeSequencer::kErrorStop);
    // Kind 3: the FES menu asks whether state 0 ended; no such state.
    CHECK(sq.command(3, {0, 1, 0xA, 0, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::SeSequencer::kErrorStatus);
    CHECK(sq.command(2, {0, 7, 0xA, 0, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    const std::uint32_t live = r;
    CHECK(sq.command(3, {0, 0, 0xA, live, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 1u); // playing
    CHECK(sq.command(3, {0, 1, 0xA, live, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 0u); // not ended
    CHECK(sq.command(3, {0, 3, 0xA, live, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, 3u); // selected | playing
    CHECK(sq.command(3, {0, 2, 0xA, live, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::kErrorUnknown);
    CHECK(sq.command(3, {1, 0, 0xA, live, 0, 0}, r, &tracks, &hs).action == hle::HookOutcome::Action::Return);
    CHECK_EQ(r, sk::SeSequencer::kErrorNoSlot); // track 1 has no player
    // Kind 1 is still not replaced.
    CHECK(sq.command(1, {}, r, &tracks, &hs).action != hle::HookOutcome::Action::Return);
}

TEST_CASE("sksound: the tick interval, from tickresolution=")
{
    using F = sk::SoundFoundation;
    CHECK_EQ(F::tickIntervalFromArgs(""), 0x1047u);
    CHECK_EQ(F::tickIntervalFromArgs("maxtrack=8"), 0x1047u);
    CHECK_EQ(F::tickIntervalFromArgs(std::string("maxtrack=8\0tickresolution=100", 29)), 10000u);
    CHECK_EQ(F::tickIntervalFromArgs("tickresolution=2000"), 4166u); // invalid: 240 Hz
}
