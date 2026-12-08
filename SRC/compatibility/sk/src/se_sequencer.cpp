#include "p3fes/sk/se_sequencer.hpp"

#include <cstdio>

namespace p3fes::sk {

using hle::HookOutcome;

namespace {

constexpr std::uint32_t kErrorUnknownCommand = 0xFFFFFECAu; // -0x136

std::string describe(const char* what, std::uint32_t kind, const std::array<std::uint32_t, 6>& a)
{
    char b[200];
    std::snprintf(b, sizeof b, "%s (kind %u: 0x%X, 0x%X, 0x%X, 0x%X, 0x%X, 0x%X)", what, kind, a[0], a[1], a[2], a[3],
                  a[4], a[5]);
    return b;
}

} // namespace

SeSequencer::SeSequencer(unsigned maxEntry, unsigned players, std::span<const std::uint8_t> iopRam, SeEngine::Log log)
    : sequences_(maxEntry), players_(players, kFreePlayer), engine_(players, iopRam, std::move(log))
{
}

HookOutcome SeSequencer::command(std::uint32_t kind, const std::array<std::uint32_t, 6>& a, std::uint32_t& result,
                                 Tracks* tracks, HardwareSynth* synth)
{
    if (kind == 2) {
        play(a, result, tracks);
        return HookOutcome::returned();
    }
    if (kind == 3) {
        status(a, result, tracks);
        return HookOutcome::returned();
    }
    if (kind == 1)
        return HookOutcome::stop(describe("Standard Kit: SE sequence player command not replaced (audio deferred)", kind, a));
    if (kind != 0) {
        result = kErrorUnknownCommand;
        return HookOutcome::returned();
    }
    const std::uint32_t sub = a[0];
    if (sub == 5) return attach(a, result, tracks, synth);
    if (sub != 0 && sub != 0xA) {
        result = kErrorUnknownCommand;
        return HookOutcome::returned();
    }
    std::uint32_t slot = a[1];
    if (slot == 0xFFFFFFFFu) { // 0x07F8: first slot whose flags & 1 are 0
        slot = 0;
        while (slot < sequences_.size() && (sequences_[slot].flags & 1u) != 0) ++slot;
    }
    if (slot >= sequences_.size()) { // 0x0848
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    Sequence& s = sequences_[slot];
    s.iop = a[2];
    s.size = a[3];
    s.flags |= 1u;
    result = slot;
    return HookOutcome::returned();
}

HookOutcome SeSequencer::attach(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks,
                               HardwareSynth* synth)
{
    if (!tracks || !synth)
        return HookOutcome::stop(describe("Standard Kit: SE sequence attach needs SKSOUND's track table and SKHSYNTH",
                                          0, a));
    std::uint32_t track = a[1];
    if (track == 0xFFFFFFFFu) track = tracks->firstFree(); // 0x08BC: SKSOUND export 16
    if (track >= tracks->count()) {                       // 0x08D4
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    const std::uint32_t oldFlags = tracks->flags(track); // 0x08E0: SKSOUND export 10
    if (oldFlags & 1u) {
        result = kErrorTrackBusy;
        return HookOutcome::returned();
    }
    const std::uint32_t slot = a[2];
    if (slot >= sequences_.size()) { // 0x0914
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    if ((sequences_[slot].flags & 1u) == 0) { // 0x093C
        result = kErrorNoData;
        return HookOutcome::returned();
    }
    std::uint32_t player = 0; // 0x0968: first player holding -1
    while (player < players_.size() && players_[player] != kFreePlayer) ++player;
    if (player >= players_.size()) {
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    // 0x0A0C: MODSESQ export 6 loads the sequence data into the player's instance.
    if (engine_.load(player, sequences_[slot].iop) != 0) {
        result = kErrorLoad;
        return HookOutcome::returned();
    }
    SeEngine::Instance& in = engine_.instance(player); // 0x0A5C
    in.port = player;
    in.vol = 0x7F;
    in.pan = 0x40;
    in.tempo = 1000;
    players_[player] = track;                  // 0x0AE8
    tracks->setWords(track, slot, 0xA);        // 0x0AE4: SKSOUND export 11
    tracks->setFlags(track, oldFlags | 1u);    // 0x0AF0: SKSOUND export 9
    std::uint32_t synthResult = 0;             // 0x0B04: SKHSYNTH export 9 (kind 2)
    const auto outcome = synth->portCommand(track, 2, 1, 1, synthResult, tracks);
    if (outcome.action != hle::HookOutcome::Action::Return) return outcome;
    result = static_cast<std::int32_t>(synthResult) < 0 ? kErrorSynth : track;
    return HookOutcome::returned();
}

void SeSequencer::status(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks)
{
    const std::uint32_t track = a[0], sub = a[1];
    std::uint32_t player = 0; // 0x0FFC: track below the count, then the player holding it
    if (tracks && track < tracks->count())
        while (player < players_.size() && players_[player] != track) ++player;
    if (!tracks || track >= tracks->count() || player >= players_.size()) {
        result = kErrorNoSlot;
        return;
    }
    if (sub != 0 && sub != 1 && sub != 3) {
        result = kErrorUnknownCommand;
        return;
    }
    if (a[2] != 0xA) { // Unknown: SKSESQ returns an uninitialised register here
        result = 0;
        return;
    }
    const std::int32_t f = engine_.flags(player, a[3]);
    if (f < 0) {
        result = kErrorStatus;
        return;
    }
    const auto v = static_cast<std::uint32_t>(f);
    result = sub == 0 ? (v >> 1) & 1u : sub == 1 ? (v >> 2) & 1u : v;
}

void SeSequencer::play(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks)
{
    const std::uint32_t track = a[0], sub = a[1];
    if (!tracks || track >= tracks->count()) { // 0x0D3C
        result = kErrorNoSlot;
        return;
    }
    const std::uint32_t flags = tracks->flags(track); // SKSOUND export 10
    if ((flags & 3) != 3) {
        result = kErrorNotPlayable;
        return;
    }
    if (tracks->entry(track).word8 != 0xA) { // SKSOUND export 15
        result = kErrorSynth;
        return;
    }
    std::uint32_t player = 0; // 0x0D8C
    while (player < players_.size() && players_[player] != track) ++player;
    if (player >= players_.size()) {
        result = kErrorNoSlot;
        return;
    }
    if (sub == 2) { // 0x0F08: stop
        if (a[2] != 0xA) {
            result = 0;
            return;
        }
        if ((flags & 0x80000) == 0) {
            result = kErrorSynth;
            return;
        }
        const std::uint32_t id = a[3];
        if (engine_.control(player, id, 0) != 0) { // export 9
            result = kErrorStop;
            return;
        }
        result = engine_.release(player, id) != 0 ? kErrorFree : 0; // export 8
        return;
    }
    if (sub != 0 && sub != 7) {
        result = kErrorUnknownCommand;
        return;
    }
    if (a[2] != 0xA) { // 0x0E18
        result = 0;
        return;
    }
    const std::int32_t id = engine_.select(player, static_cast<std::uint8_t>(a[3]), static_cast<std::uint8_t>(a[4]));
    if (id < 0) { // 0x0E6C
        result = kErrorSynth;
        return;
    }
    if (engine_.control(player, static_cast<std::uint32_t>(id), sub == 7 ? 1u : 0x101u) != 0) { // 0x0EBC
        result = kErrorStart;
        return;
    }
    tracks->setFlags(track, flags | 0x80010u); // 0x0EF8: SKSOUND export 9
    result = static_cast<std::uint32_t>(id);
}

} // namespace p3fes::sk
