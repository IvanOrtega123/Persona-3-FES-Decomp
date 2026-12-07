#include "p3fes/cri/ps2rna.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace p3fes::cri {

namespace {

std::uint32_t word(std::span<const std::uint8_t> b, std::size_t at)
{
    std::uint32_t v = 0;
    if (b.size() >= at + 4) std::memcpy(&v, b.data() + at, 4);
    return v;
}

void put(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    if (b.size() < at + 4) b.resize(at + 4, 0);
    std::memcpy(b.data() + at, &v, 4);
}

std::string hex(std::uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "0x%08X", v);
    return t;
}

iop::RpcResult stop(const std::string& what) { return {iop::RpcStatus::Unimplemented, "cri ps2rna: " + what}; }

iop::RpcResult notReplaced(unsigned n)
{
    char t[64];
    std::snprintf(t, sizeof t, "IOP function 0x%X not replaced", n);
    return stop(t);
}

} // namespace

void Ps2rnaIop::log(const std::string& line) const
{
    if (log_) log_(line);
}

Ps2rnaIop::Player* Ps2rnaIop::player(std::uint32_t handle)
{
    if (handle < kHandleBase || (handle - kHandleBase) % kHandleStride != 0) return nullptr;
    const auto i = (handle - kHandleBase) / kHandleStride;
    return i < kPlayers && players_[i].used ? &players_[i] : nullptr;
}

Ps2rnaIop::Ps2rnaIop(DtxServer& dtx, StreamJoints& joints, std::function<void(const std::string&)> logger,
                     PcmOutput output)
    : dtx_(dtx), joints_(joints), log_(std::move(logger)), output_(std::move(output))
{
    for (const unsigned n : {0xDu, 0xEu, 0xFu, 0x10u, 0x11u})
        dtx.setUserFunction(n, [n](std::vector<std::uint8_t>&) { return notReplaced(n); });

    // 0x12B8: +0 channel count, +4 PSM core number, +8.. one stream joint per channel -> +0 player
    // (0 when all 16 are used).
    dtx.setUserFunction(8, [this](std::vector<std::uint8_t>& b) {
        const std::span<const std::uint8_t> in(b);
        const auto nch = word(in, 0);
        const auto core = word(in, 4);
        // PSM_Create (0x2350) refuses core >= 2 and a negative channel count; IOPRNA then prints
        // "can't create PSM" and loops forever.
        if (core >= 2 || static_cast<std::int32_t>(nch) < 0)
            return stop("player create: PSM_Create refuses core " + std::to_string(core) + ", " +
                        std::to_string(static_cast<std::int32_t>(nch)) + " channels (the original hangs)");
        // Decision: more than 2 channels would overwrite the player's volume word in the original.
        if (nch > kMaxChannels) return stop("player create with " + std::to_string(nch) + " channels not replaced");
        std::uint32_t handle = 0;
        for (unsigned i = 0; i < kPlayers; ++i) {
            if (players_[i].used) continue;
            Player p;
            p.used = true;
            p.maxChannels = p.channels = nch;
            p.core = core;
            for (unsigned c = 0; c < nch; ++c) {
                p.joints[c] = word(in, 8 + c * 4);
                if (!joints_.find(p.joints[c]))
                    return stop("player create with unknown stream joint " + hex(p.joints[c]));
            }
            // PSM_Create: output setting 1 in output mode 2, else the mode; channel volumes 0xFF.
            p.outputSetting = mode_ == 2 ? 1 : mode_;
            p.frequency = frequency_; // 0x2768 with the base frequency, after create
            players_[i] = p;
            handle = kHandleBase + i * kHandleStride;
            log("cri ps2rna: player " + hex(handle) + " created, " + std::to_string(nch) + " channel(s), core " +
                std::to_string(core));
            break;
        }
        put(b, 0, handle);
        return iop::RpcResult{};
    });
    // 0x13D0: +0 player; destroys its PSM and frees the slot (handle unchecked).
    dtx.setUserFunction(9, [this](std::vector<std::uint8_t>& b) {
        auto* p = player(word(std::span<const std::uint8_t>(b), 0));
        if (!p) return stop("destroy of unknown player " + hex(word(std::span<const std::uint8_t>(b), 0)));
        if (p->stream) p->stream->close();
        *p = Player{};
        return iop::RpcResult{};
    });
    // 0x1408: engine set-up (0x1C70: three words, re-creates the PSMs of existing players) and the
    // channel 1 binding (receive 0xEA0, send 0x10F8).
    dtx.setUserFunction(0xA, [this](std::vector<std::uint8_t>& b) {
        const std::span<const std::uint8_t> in(b);
        for (const auto& p : players_)
            if (p.used) return stop("engine set-up with players present (PSM re-create) not replaced");
        if (!dtx_.channel(kChannel).active)
            return stop("engine set-up without DTX channel 1 (the original prints E0100902 and hangs)");
        setUpArgs_ = {word(in, 0), word(in, 4), word(in, 8)};
        setUp_ = true;
        dtx_.attach(kChannel, {[this](std::span<const std::uint8_t> d) { return commands(d); },
                               // 0x10F8: always reports 0 entries.
                               [](std::span<std::uint8_t> r) -> std::optional<std::string> {
                                   if (r.size() < 4) return "cri ps2rna: exchange buffer too small";
                                   std::memset(r.data(), 0, 4);
                                   return std::nullopt;
                               }});
        log("cri ps2rna: engine set-up " + std::to_string(setUpArgs_[0]) + ", " + hex(setUpArgs_[1]) + ", " +
            hex(setUpArgs_[2]) + "; DTX channel 1 bound (PLACEHOLDER: no PSM mixer, no output)");
        return iop::RpcResult{};
    });
    // 0x1494: set the output mode from +0, then shut the engine down (0x20C8) and initialise it
    // again (0x1FAC). The shutdown is not modelled: stop if the engine is already up.
    dtx.setUserFunction(0xB, [this](std::vector<std::uint8_t>& b) {
        if (inits_ != 0) return stop("output mode change with the engine running (restart) not replaced");
        setMode(word(std::span<const std::uint8_t>(b), 0));
        ++inits_;
        return iop::RpcResult{};
    });
    // 0x14C8: base sampling frequency from +0, initialise the engine (once; 0x1FAC counts calls
    // and only the first does the work), return the output mode in +0.
    dtx.setUserFunction(0xC, [this](std::vector<std::uint8_t>& b) {
        frequency_ = word(std::span<const std::uint8_t>(b), 0);
        ++inits_;
        log("cri ps2rna: engine init, base frequency " + std::to_string(frequency_) + " Hz, output mode " +
            std::to_string(mode_) + " (PLACEHOLDER: no SPU2 voices set up, no audio)");
        put(b, 0, mode_);
        return iop::RpcResult{};
    });
}

void Ps2rnaIop::setMode(std::uint32_t mode)
{
    // 0x1798: only 0, 1 and 2 are accepted; others leave the mode unchanged.
    if (mode <= 2) mode_ = mode;
}

std::optional<std::string> Ps2rnaIop::commands(std::span<const std::uint8_t> data)
{
    // 0xEA0: +0 count, 16-byte entries from +0x10: {s16 command, player at +4, arguments at +8
    // and +0xC}. Commands 14 and above are skipped, like 6 and 7.
    if (data.size() < 0x10) return "cri ps2rna: exchange buffer too small";
    const auto count = static_cast<std::int32_t>(word(data, 0));
    for (std::int32_t i = 0; i < count; ++i) {
        const std::size_t at = 0x10 + static_cast<std::size_t>(i) * 0x10;
        if (at + 0x10 > data.size()) return "cri ps2rna: command count beyond the exchange buffer";
        std::int16_t cmd = 0;
        std::memcpy(&cmd, data.data() + at, 2);
        const auto a = word(data, at + 8);
        const auto b = word(data, at + 0xC);
        if (cmd < 0 || cmd >= 14 || cmd == 6 || cmd == 7) continue;
        if (cmd == 11) { // global: .sdata 0xD308 = argument byte, then 0x21C8
            global11_ = static_cast<std::uint8_t>(a);
            continue;
        }
        auto* p = player(word(data, at + 4));
        if (!p) return "cri ps2rna: command " + std::to_string(cmd) + " for unknown player " + hex(word(data, at + 4));
        switch (cmd) {
        case 0: // PSM start (0x265C)
            if (auto err = start(*p, word(data, at + 4))) return err;
            break;
        case 1: // PSM stop (0x26DC)
        case 2:
            if (cmd == 2 && a == 1) {
                if (auto err = start(*p, word(data, at + 4))) return err;
                break;
            }
            p->playing = false;
            if (p->stream) p->stream->clear();
            break;
        case 3:                                        // +8 and 0x2DC4
            if (a > kMaxChannels) return "cri ps2rna: channel count " + std::to_string(a) + " not replaced";
            if (p->playing && a != p->channels) return "cri ps2rna: channel count change while playing not replaced";
            p->channels = a;
            break;
        case 4:                                        // 0x2768
            p->frequency = a;
            if (p->stream) p->stream->setRate(a);
            break;
        case 5:                                        // +0x18 and 0x2998 for every channel
            p->volume = b;
            for (unsigned c = 0; c < p->channels && c < kMaxChannels; ++c) p->channelVolume[c] = b;
            applyVolume(*p);
            log("cri ps2rna: player " + hex(word(data, at + 4)) + " volume " + std::to_string(static_cast<std::int32_t>(b)));
            break;
        case 8: p->discard = static_cast<std::uint8_t>(a); break;
        case 9: p->command9 = {a, b}; break;           // 0x2A24
        case 10: {
            p->setting2 = static_cast<std::uint8_t>(a);
            if (static_cast<std::int8_t>(a) == 1) {
                p->outputSetting = 0;                  // 0x2C38(psm, 0)
            } else {
                p->outputSetting = 1;                  // 0x2C38(psm, 1)
                // The original passes channel 0 for every channel (a1 is cleared in the delay slot).
                if (p->channels > 0) p->channelVolume[0] = p->volume;
            }
            applyVolume(*p);
            break;
        }
        case 12:
            p->setting3 = static_cast<std::uint8_t>(a);
            p->outputSetting = static_cast<std::uint32_t>(static_cast<std::int8_t>(a)); // 0x2C38
            break;
        case 13: p->command13 = a; break;              // 0x2ACC
        default: break;
        }
    }
    return std::nullopt;
}

std::optional<std::string> Ps2rnaIop::start(Player& p, std::uint32_t handle)
{
    if (!output_.open) return "cri ps2rna: player start without an audio output (PSM mixer and output) not replaced";
    if (p.channels == 0 || p.frequency == 0)
        return "cri ps2rna: player start with " + std::to_string(p.channels) + " channel(s) at " +
               std::to_string(p.frequency) + " Hz not replaced";
    if (!p.stream || p.stream->channels() != p.channels) {
        if (p.stream) p.stream->close();
        p.stream = output_.open("cri player " + hex(handle), p.channels, p.frequency);
        if (!p.stream) return "cri ps2rna: the host mixer refused a stream";
        log("cri ps2rna: player " + hex(handle) + " started, " + std::to_string(p.channels) + " channel(s) at " +
            std::to_string(p.frequency) + " Hz");
    }
    // PSM start (0x265C) stops first, so a restart begins from the data now queued.
    p.stream->clear();
    p.stream->setRate(p.frequency);
    applyVolume(p);
    p.playing = true;
    p.owed = 0;
    p.last = -1;
    return std::nullopt;
}

void Ps2rnaIop::applyVolume(Player& p) const
{
    if (!p.stream) return;
    // 0x2998 clamps the level to 0..255. The mixer (0x30A4) copies at 0xFF, writes silence at 0,
    // halves at 0x80 and quarters at 0x40 (Observed); Hypothesis: level / 256 in between.
    // PLACEHOLDER: pan (0x27E4 tables at .data 0xD310/0xD38C, command 9) and the output setting
    // are not applied; mono plays on both sides.
    auto gain = [](std::uint32_t v) {
        const auto l = std::clamp(static_cast<std::int32_t>(v), 0, 0xFF);
        return l == 0xFF ? 1.0f : static_cast<float>(l) / 256.0f;
    };
    const float l = gain(p.channelVolume[0]);
    const float r = p.channels >= 2 ? gain(p.channelVolume[1]) : l;
    p.stream->setVolume(l, r);
}

std::optional<std::string> Ps2rnaIop::play(Player& p, double seconds)
{
    if (p.last < 0) p.last = seconds;
    p.owed += std::max(0.0, seconds - p.last) * p.frequency;
    p.last = seconds;
    constexpr int kSamples = kBlockBytes / 2;
    // A stall in the guest does not make the player catch up more than a second.
    p.owed = std::min(p.owed, static_cast<double>(p.frequency));
    std::vector<std::int16_t> block(static_cast<std::size_t>(kSamples) * p.channels);
    while (p.owed >= kSamples) {
        p.owed -= kSamples;
        bool any = false;
        std::fill(block.begin(), block.end(), std::int16_t{0});
        for (unsigned c = 0; c < p.channels; ++c) {
            auto* j = joints_.find(p.joints[c]);
            if (!j) return "cri ps2rna: player names no stream joint " + hex(p.joints[c]);
            Chunk ck;
            if (auto err = j->getChunk(1, kBlockBytes, ck)) return err;
            if (ck.size <= 0) continue;
            if (ck.size < kBlockBytes) { // like 0x30A4: a short chunk goes back and the input is silent
                if (auto err = j->ungetChunk(1, ck)) return err;
                continue;
            }
            if (static_cast<std::uint64_t>(ck.address) + kBlockBytes > output_.iopRam.size())
                return "cri ps2rna: PCM chunk " + hex(ck.address) + " outside IOP RAM";
            // Little-endian signed 16-bit samples (the mixer reads them with lh).
            const std::uint8_t* src = output_.iopRam.data() + ck.address;
            for (int i = 0; i < kSamples; ++i)
                block[static_cast<std::size_t>(i) * p.channels + c] =
                    static_cast<std::int16_t>(src[2 * i] | (src[2 * i + 1] << 8));
            if (auto err = j->putChunk(0, ck)) return err;
            any = true;
        }
        if (!any) {
            ++p.starved;
            continue;
        }
        ++p.blocks;
        p.stream->push(block);
    }
    return std::nullopt;
}

std::optional<std::string> Ps2rnaIop::vblank(double seconds)
{
    for (auto& p : players_)
        if (p.used && p.playing && p.stream)
            if (auto err = play(p, seconds)) return err;
    // 0x1234 / 0x1140: for every player with the discard setting 1, move every chunk on lane 1 of
    // each of its channels' joints back to lane 0 until all are empty.
    for (auto& p : players_) {
        if (!p.used || p.discard != 1) continue;
        for (unsigned c = 0; c < p.channels && c < kMaxChannels; ++c) {
            auto* j = joints_.find(p.joints[c]);
            if (!j) return "cri ps2rna: player names no stream joint " + hex(p.joints[c]);
            for (;;) {
                Chunk ck;
                if (auto err = j->getChunk(1, 0x7FFFFFFF, ck)) return err;
                if (ck.size <= 0) break;
                if (auto err = j->putChunk(0, ck)) return err;
            }
        }
    }
    return std::nullopt;
}

} // namespace p3fes::cri
