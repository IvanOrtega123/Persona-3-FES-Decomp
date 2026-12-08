#include "p3fes/sk/sound_foundation.hpp"

#include <cstdio>

namespace p3fes::sk {

using hle::HookOutcome;

namespace {

std::string text(const char* what, std::uint32_t v)
{
    char b[160];
    std::snprintf(b, sizeof b, "%s 0x%X", what, v);
    return b;
}

HookOutcome fail(const audio::Libsd::Error& e) { return HookOutcome::stop("Standard Kit: " + *e); }

// SKSOUND scales 7-bit levels for libsd: master volume v * 0x81 & 0x7FFF (0x00000B44),
// effect depth v * 0x7FFF / 127 (0x00000C18, division by multiply-high).
std::uint16_t masterVolume(std::uint32_t v) { return static_cast<std::uint16_t>((v * 0x81u) & 0x7FFFu); }
std::uint16_t effectDepth(std::uint32_t v) { return static_cast<std::uint16_t>((v * 0x7FFFu) / 127u); }

} // namespace

SoundFoundation::SoundFoundation(audio::Libsd& sd, std::function<void(const std::string&)> log,
                                 std::span<const std::uint8_t> iopRam)
    : sd_(sd), log_(std::move(log)), iopRam_(iopRam)
{
}

HookOutcome SoundFoundation::command(runtime::GuestMemory& m, std::uint32_t buffer, std::uint32_t size,
                                     std::uint32_t& result)
{
    if (size < 0x20) return HookOutcome::stop(text("Standard Kit: command buffer shorter than its fields, size", size));
    // Handler at SKSOUND 0x00000D30: module number = byte 3 of the first word, & 0x7F.
    const unsigned module = (m.load32(buffer) >> 24) & 0x7F;
    if (module == 0) return module0(m, buffer, result);
    if ((module == 1 || module == 4) && moduleArgs_) {
        std::array<std::uint32_t, 6> a{};
        for (unsigned i = 0; i < 6; ++i) a[i] = m.load32(buffer + 8 + i * 4);
        const std::uint32_t kind = m.load32(buffer + 4);
        std::string warning;
        if (module == 1) {
            if (!hsyn_) {
                const auto args = moduleArgs_("SKHSYNTH.IRX");
                if (!args) {
                    result = kErrorUnknown; // SKSOUND 0x0D30: no handler registered for the module
                    return HookOutcome::returned();
                }
                hsyn_.emplace(HardwareSynth::maxEntryFromArgs(*args, &warning));
            }
            if (log_ && !warning.empty()) log_(warning);
            return hsyn_->command(kind, a, result, trackTable());
        }
        if (!sesq_) {
            const auto args = moduleArgs_("SKSESQ.IRX");
            if (!args) {
                result = kErrorUnknown;
                return HookOutcome::returned();
            }
            std::string warning2;
            sesq_.emplace(SeSequencer::maxEntryFromArgs(*args, &warning), SeSequencer::playersFromArgs(*args, &warning2),
                          iopRam_, log_);
            if (seSink_) sesq_->setSink(seSink_);
            if (log_ && !warning2.empty()) log_(warning2);
        }
        if (log_ && !warning.empty()) log_(warning);
        // SKSESQ imports SKHSYNTH; its attach calls SKHSYNTH directly.
        if (!hsyn_) {
            if (const auto hargs = moduleArgs_("SKHSYNTH.IRX")) hsyn_.emplace(HardwareSynth::maxEntryFromArgs(*hargs));
        }
        return sesq_->command(kind, a, result, trackTable(), hsyn_ ? &*hsyn_ : nullptr);
    }
    // On hardware SKHSYNTH and SKSESQ serve other modules (the game uses 1 and 4).
    std::string args;
    for (std::uint32_t off = 4; off < 0x20; off += 4) args += text(off == 4 ? " kind" : ",", m.load32(buffer + off));
    return HookOutcome::stop(text("Standard Kit: module not replaced (SKHSYNTH/SKSESQ),", module) + args);
}

std::uint32_t SoundFoundation::tickInterval()
{
    if (tickInterval_ == 0) {
        tickInterval_ = kDefaultTickInterval;
        if (moduleArgs_) {
            if (const auto args = moduleArgs_("SKSOUND.IRX")) tickInterval_ = tickIntervalFromArgs(*args);
        }
    }
    return tickInterval_;
}

void SoundFoundation::advance(double guestSeconds)
{
    if (!sesq_ || guestSeconds <= 0) return;
    const std::uint32_t interval = tickInterval();
    const auto due = static_cast<std::uint64_t>(guestSeconds * 1e6 / interval);
    if (due <= ticks_) return;
    // A host stall longer than a second is not replayed tick by tick.
    const std::uint64_t maxCatchUp = 1000000u / interval + 1;
    if (due - ticks_ > maxCatchUp) ticks_ = due - maxCatchUp;
    while (ticks_ < due) {
        sesq_->tick(interval);
        ++ticks_;
    }
}

void SoundFoundation::setSeSink(SeEngine::Sink sink)
{
    seSink_ = std::move(sink);
    if (sesq_) sesq_->setSink(seSink_);
}

Tracks* SoundFoundation::trackTable()
{
    if (!tracks_ && moduleArgs_) {
        if (const auto args = moduleArgs_("SKSOUND.IRX")) {
            std::string warning;
            tracks_.emplace(countFromModuleArgs(*args, "maxtrack=", "SKSOUND", 8, &warning));
            if (log_ && !warning.empty()) log_(warning);
        }
    }
    return tracks_ ? &*tracks_ : nullptr;
}

HookOutcome SoundFoundation::module0(runtime::GuestMemory& m, std::uint32_t buffer, std::uint32_t& result)
{
    // Module 0 handler (0x00000E20): kind at +4, its arguments from +8 (jump table at .rodata 0x16F0).
    const std::uint32_t kind = m.load32(buffer + 4);
    const std::uint32_t a[5] = {m.load32(buffer + 8), m.load32(buffer + 0xC), m.load32(buffer + 0x10),
                                m.load32(buffer + 0x14), m.load32(buffer + 0x18)};
    switch (kind) {
    case 0:
    case 1:
        result = 0;
        return HookOutcome::returned();
    case 2: // settings (0x00000A64): a[0] unused, a[1] = subcommand, then its arguments
        return setting(a[1], a[2], a[3], a[4], result);
    case 3: // 0x00000D08: a[1] = 0 returns SKSOUND's timer tick count
        if (a[1] != 0) {
            result = kErrorUnknown;
            return HookOutcome::returned();
        }
        return HookOutcome::stop("Standard Kit: tick count requested; SKSOUND's timer is not modelled");
    case 10: { // 0x00000A00: voice transfer from IOP memory, buffer {channel, IOP address, SPU address, size}
        // SKSOUND: VoiceTrans(channel (sign-extended 16 bits), mode 0 = DMA write, iop, spu, size);
        // if that is >= 0, VoiceTransStatus(channel, 1) waits; the result is VoiceTrans's.
        const auto channel = static_cast<std::int16_t>(a[0] & 0xFFFFu);
        const std::uint32_t iop = a[1], spu = a[2], bytes = a[3];
        if (iop >= iopRam_.size()) return HookOutcome::stop(text("Standard Kit: voice transfer from outside IOP RAM, address", iop));
        std::int32_t r = 0;
        audio::Libsd::Error e;
        if ((e = sd_.voiceTrans(channel, 0, iopRam_.subspan(iop), spu, bytes, r))) return fail(e);
        std::uint32_t done = 0;
        if ((e = sd_.voiceTransStatus(channel, 1, done))) return fail(e);
        if (log_) log_(text("Standard Kit: voice transfer to sound memory, bytes", bytes) + text(" at SPU", spu));
        result = static_cast<std::uint32_t>(r);
        return HookOutcome::returned();
    }
    default:
        result = kErrorUnknown;
        return HookOutcome::returned();
    }
}

HookOutcome SoundFoundation::setting(std::uint32_t sub, std::uint32_t a1, std::uint32_t a2, std::uint32_t a3,
                                     std::uint32_t& result)
{
    result = 0;
    audio::Libsd::Error e;
    switch (sub) {
    case 0x80: // master volume of core 1, left/right
        if ((e = sd_.setParam(0x0981, masterVolume(a1)))) return fail(e);
        if ((e = sd_.setParam(0x0A81, masterVolume(a2)))) return fail(e);
        return HookOutcome::returned();
    case 0x81: // mute, both cores (core attribute 6)
        if ((e = sd_.setCoreAttr(0x6, static_cast<std::uint16_t>(a1)))) return fail(e);
        if ((e = sd_.setCoreAttr(0x7, static_cast<std::uint16_t>(a1)))) return fail(e);
        return HookOutcome::returned();
    case 0x82: // effect enable, both cores (core attribute 2)
        if ((e = sd_.setCoreAttr(0x2, static_cast<std::uint16_t>(a1)))) return fail(e);
        if ((e = sd_.setCoreAttr(0x3, static_cast<std::uint16_t>(a1)))) return fail(e);
        return HookOutcome::returned();
    case 0x83: { // effect attributes, core 0 then core 1 (the second only if the first succeeds)
        audio::EffectAttr attr;
        attr.mode = a1;
        attr.delay = a2;
        attr.feedback = a3;
        if ((e = sd_.setEffectAttr(0, attr))) return fail(e);
        if ((e = sd_.setEffectAttr(1, attr))) return fail(e);
        if (log_) log_(text("Standard Kit: effect mode (PLACEHOLDER, not applied)", a1));
        return HookOutcome::returned(); // libsd's result: 0 on success
    }
    case 0x84: // effect depth: EVOL left/right of both cores
        if ((e = sd_.setParam(0x0B80, effectDepth(a1)))) return fail(e);
        if ((e = sd_.setParam(0x0C80, effectDepth(a2)))) return fail(e);
        if ((e = sd_.setParam(0x0B81, effectDepth(a1)))) return fail(e);
        if ((e = sd_.setParam(0x0C81, effectDepth(a2)))) return fail(e);
        return HookOutcome::returned();
    case 0x8F: // S/PDIF mode (core attribute 0xA)
        if ((e = sd_.setCoreAttr(0xA, static_cast<std::uint16_t>(a1)))) return fail(e);
        return HookOutcome::returned();
    case 1:
    case 2: // calls into SKSOUND's track table (0x000012B4 / 0x00001308): purpose not known yet
        return HookOutcome::stop(text("Standard Kit: settings subcommand not replaced:", sub));
    default:
        result = kErrorUnknown;
        return HookOutcome::returned();
    }
}

} // namespace p3fes::sk
