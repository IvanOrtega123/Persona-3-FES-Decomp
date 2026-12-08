#include "p3fes/audio/libsd.hpp"

#include <algorithm>
#include <cstdio>

namespace p3fes::audio {

namespace {

std::string text(const char* what, std::uint32_t v)
{
    char b[128];
    std::snprintf(b, sizeof b, "%s 0x%04X", what, v);
    return b;
}

unsigned regOf(std::uint16_t e) { return e >> 8; }
unsigned voiceOf(std::uint16_t e) { return (e >> 1) & 0x1F; }
constexpr unsigned kVoices = 24;

// Voice entries: register | voice << 1 | core, voice 0-23, bits 6-7 clear.
bool voiceEntry(std::uint16_t e) { return (e & 0xC0) == 0 && voiceOf(e) < kVoices; }
// Core entries without a voice: low byte = core (MMIX, switches, core addresses, core attributes).
bool coreEntry(std::uint16_t e) { return (e & 0xFE) == 0; }
// Core parameters (MVOL..MVOLX): low byte = 0x80 | core.
bool coreParamEntry(std::uint16_t e) { return (e & 0xFE) == 0x80; }

// Values only playback produces: refused in both directions (writes are read-only registers on
// the SPU2, reads would need the voices to run).
bool playbackParam(unsigned r)
{
    return r == reg::kEnvX || r == reg::kVolXL || r == reg::kVolXR || r == reg::kMVolXL || r == reg::kMVolXR;
}

Libsd::Error checkParam(std::uint16_t e)
{
    const unsigned r = regOf(e);
    if (r <= reg::kVolXR) {
        if (!voiceEntry(e)) return text("libsd: invalid voice parameter entry", e);
    } else if (r == reg::kMMix) {
        if (!coreEntry(e)) return text("libsd: invalid MMIX entry", e);
    } else if (r <= reg::kMVolXR) {
        if (!coreParamEntry(e)) return text("libsd: invalid core parameter entry", e);
    } else {
        return text("libsd: not a parameter entry", e);
    }
    return std::nullopt;
}

} // namespace

Libsd::Error Libsd::setParam(std::uint16_t entry, std::uint16_t value)
{
    if (auto err = checkParam(entry)) return err;
    if (playbackParam(regOf(entry))) return text("libsd: write to a read-only parameter", entry);
    params_[entry] = value;
    return std::nullopt;
}

Libsd::Error Libsd::getParam(std::uint16_t entry, std::uint16_t& value) const
{
    if (auto err = checkParam(entry)) return err;
    if (regOf(entry) == reg::kEnvX && playback_) {
        value = playback_->envx(entry & 1u, voiceOf(entry));
        return std::nullopt;
    }
    if (playbackParam(regOf(entry)))
        return text("libsd: parameter produced by playback, which is not rendered yet:", entry);
    const auto it = params_.find(entry);
    if (it == params_.end()) return text("libsd: parameter never set (power-on value unknown):", entry);
    value = it->second;
    return std::nullopt;
}

Libsd::Error Libsd::setSwitch(std::uint16_t entry, std::uint32_t value)
{
    const unsigned r = regOf(entry);
    if (r < reg::kPmon || r > reg::kVMixER || !coreEntry(entry)) return text("libsd: invalid switch entry", entry);
    if (value > 0xFFFFFFu) return text("libsd: switch value wider than 24 voices for entry", entry);
    if (r == reg::kEndX) return text("libsd: write to the read-only ENDX switch", entry);
    const unsigned core = entry & 1u;
    if (r == reg::kKon) {
        keyed_[core] |= value;
        if (playback_) playback_->keyOn(core, value);
        return std::nullopt;
    }
    if (r == reg::kKoff) {
        keyed_[core] &= ~value;
        if (playback_) playback_->keyOff(core, value);
        return std::nullopt;
    }
    switches_[entry] = value;
    return std::nullopt;
}

Libsd::Error Libsd::getSwitch(std::uint16_t entry, std::uint32_t& value) const
{
    const unsigned r = regOf(entry);
    if (r < reg::kPmon || r > reg::kVMixER || !coreEntry(entry)) return text("libsd: invalid switch entry", entry);
    if (r == reg::kEndX && playback_) {
        value = playback_->endx(entry & 1u);
        return std::nullopt;
    }
    if (r == reg::kKon || r == reg::kKoff || r == reg::kEndX)
        return text("libsd: switch produced by playback, which is not rendered yet:", entry);
    const auto it = switches_.find(entry);
    if (it == switches_.end()) return text("libsd: switch never set (power-on value unknown):", entry);
    value = it->second;
    return std::nullopt;
}

Libsd::Error Libsd::setAddr(std::uint16_t entry, std::uint32_t value)
{
    const unsigned r = regOf(entry);
    const bool ok = (r >= reg::kEsa && r <= reg::kIrqa && coreEntry(entry)) ||
                    (r >= reg::kSsa && r <= reg::kNax && voiceEntry(entry));
    if (!ok) return text("libsd: invalid address entry", entry);
    if (r == reg::kNax) return text("libsd: write to the read-only NAX address", entry);
    if (value >= kSpuRamSize) return text("libsd: address outside sound memory for entry", entry);
    addrs_[entry] = value;
    return std::nullopt;
}

Libsd::Error Libsd::getAddr(std::uint16_t entry, std::uint32_t& value) const
{
    const unsigned r = regOf(entry);
    const bool ok = (r >= reg::kEsa && r <= reg::kIrqa && coreEntry(entry)) ||
                    (r >= reg::kSsa && r <= reg::kNax && voiceEntry(entry));
    if (!ok) return text("libsd: invalid address entry", entry);
    if (r == reg::kNax) return text("libsd: address produced by playback, which is not rendered yet:", entry);
    const auto it = addrs_.find(entry);
    if (it == addrs_.end()) return text("libsd: address never set (power-on value unknown):", entry);
    value = it->second;
    return std::nullopt;
}

Libsd::Error Libsd::setCoreAttr(std::uint16_t entry, std::uint16_t value)
{
    const unsigned attr = entry & ~1u;
    if (attr != 2 && attr != 4 && attr != 6 && attr != 8 && attr != 0xA) return text("libsd: invalid core attribute", entry);
    coreAttrs_[entry] = value;
    return std::nullopt;
}

Libsd::Error Libsd::getCoreAttr(std::uint16_t entry, std::uint16_t& value) const
{
    const unsigned attr = entry & ~1u;
    if (attr != 2 && attr != 4 && attr != 6 && attr != 8 && attr != 0xA) return text("libsd: invalid core attribute", entry);
    const auto it = coreAttrs_.find(entry);
    if (it == coreAttrs_.end()) return text("libsd: core attribute never set (power-on value unknown):", entry);
    value = it->second;
    return std::nullopt;
}

Libsd::Error Libsd::setEffectAttr(unsigned core, const EffectAttr& attr)
{
    if (core > 1) return text("libsd: effect attributes for invalid core", core);
    if ((attr.mode & 0xFF) > 9 || (attr.mode & ~0x1FFu) != 0) return text("libsd: invalid effect mode", attr.mode);
    effect_[core] = attr;
    return std::nullopt;
}

Libsd::Error Libsd::voiceTrans(std::int16_t channel, std::uint16_t mode, std::span<const std::uint8_t> iop,
                              std::uint32_t spuAddr, std::uint32_t size, std::int32_t& result)
{
    (void)channel; // libsd masks it to 0/1; both channels behave alike here (no busy state)
    constexpr std::uint16_t kModeIo = 8, kWrite = 0;
    if ((mode & kModeIo) != 0) return text("libsd: voice transfer in IO mode not modelled, mode", mode);
    if ((mode & 3u) != kWrite) return text("libsd: voice transfer other than a DMA write, mode", mode);
    const std::uint64_t bytes = (static_cast<std::uint64_t>(size) + 63u) / 64u * 64u;
    if (spuAddr >= kSpuRamSize || bytes > kSpuRamSize - spuAddr)
        return text("libsd: voice transfer past the end of sound memory, SPU address", spuAddr);
    if (bytes > iop.size()) return text("libsd: voice transfer source outside IOP memory, size", size);
    std::copy_n(iop.begin(), static_cast<std::ptrdiff_t>(bytes), spuRam_.begin() + spuAddr);
    transferred_ += bytes;
    result = static_cast<std::int32_t>(size);
    return std::nullopt;
}

Libsd::Error Libsd::voiceTransStatus(std::int16_t channel, std::int16_t flag, std::uint32_t& result) const
{
    (void)channel;
    if (flag != 1) return text("libsd: voice transfer status poll (flag 0) not modelled, flag", static_cast<std::uint16_t>(flag));
    result = 1;
    return std::nullopt;
}

} // namespace p3fes::audio
