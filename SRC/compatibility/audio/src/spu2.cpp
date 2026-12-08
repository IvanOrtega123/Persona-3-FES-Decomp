#include "p3fes/audio/spu2.hpp"

#include <algorithm>

namespace p3fes::audio {

namespace {

// ADPCM prediction filters (psx-spx "SPU ADPCM"), in 64ths.
constexpr std::int32_t kPos[5] = {0, 60, 115, 98, 122};
constexpr std::int32_t kNeg[5] = {0, 0, -52, -55, -60};

std::uint16_t entry(unsigned core, unsigned v, std::uint16_t r)
{
    return static_cast<std::uint16_t>((r << 8) | (v << 1) | core);
}

// A fixed volume register (bit 15 clear): a signed 15-bit value, doubled.
std::int32_t fixedVolume(std::uint16_t raw) { return static_cast<std::int16_t>(static_cast<std::uint16_t>(raw << 1)); }

// One envelope step (psx-spx "SPU ADSR"): `rate` 0..127 = shift << 2 | step bits.
struct Step {
    std::uint32_t cycles;
    std::int32_t step;
};
Step envelopeStep(unsigned rate, bool decrease, bool exponential, std::int32_t level)
{
    const int shift = static_cast<int>(rate >> 2);
    const int bits = static_cast<int>(rate & 3);
    std::int32_t step = decrease ? -8 + bits : 7 - bits;
    std::uint32_t cycles = 1u << std::max(0, shift - 11);
    step = step * (1 << std::max(0, 11 - shift));
    if (exponential && !decrease && level > 0x6000) cycles *= 4;
    if (exponential && decrease) step = step * level / 0x8000;
    return {cycles, step};
}

} // namespace

Spu2::Spu2(Libsd& sd, std::function<void(const std::string&)> log) : sd_(sd), log_(std::move(log))
{
    sd_.setPlayback(this);
}

Spu2::~Spu2() { sd_.setPlayback(nullptr); }

std::uint16_t Spu2::reg(unsigned core, unsigned v, std::uint16_t r, std::uint16_t fallback) const
{
    return sd_.param(entry(core, v, r)).value_or(fallback);
}

void Spu2::decodeBlock(const std::uint8_t* block, std::int16_t out[28], std::int32_t& prev1, std::int32_t& prev2)
{
    int shift = block[0] & 0x0F;
    if (shift > 12) shift = 9; // psx-spx: shift values 13-15 behave as 9
    const unsigned filter = std::min<unsigned>((block[0] >> 4) & 7u, 4u);
    for (unsigned i = 0; i < 28; ++i) {
        const std::uint8_t b = block[2 + i / 2];
        const int nibble = (i & 1) ? (b >> 4) : (b & 0x0F);
        std::int32_t s = static_cast<std::int16_t>(static_cast<std::uint16_t>(nibble << 12)) >> shift;
        s += (prev1 * kPos[filter] + prev2 * kNeg[filter] + 32) / 64;
        s = std::clamp(s, -0x8000, 0x7FFF);
        out[i] = static_cast<std::int16_t>(s);
        prev2 = prev1;
        prev1 = s;
    }
}

void Spu2::loadBlock(unsigned, unsigned, Voice& x)
{
    const auto ram = sd_.soundMemory();
    x.addr &= (Libsd::kSpuRamSize - 1) & ~15u;
    const std::uint8_t* b = ram.data() + x.addr;
    x.flags = b[1];
    if (x.flags & 4) x.loop = x.addr;
    decodeBlock(b, x.block.data(), x.prev1, x.prev2);
    x.index = 0;
}

void Spu2::keyOn(unsigned core, std::uint32_t voices)
{
    core &= 1;
    for (unsigned v = 0; v < kVoices; ++v) {
        if ((voices & (1u << v)) == 0) continue;
        Voice& x = voice(core, v);
        x = Voice{};
        x.addr = sd_.addr(entry(core, v, reg::kSsa)).value_or(0);
        x.loop = x.addr;
        loadBlock(core, v, x);
        x.current = x.block[0];
        x.phase = Phase::Attack;
        endx_[core] &= ~(1u << v);
    }
}

void Spu2::keyOff(unsigned core, std::uint32_t voices)
{
    core &= 1;
    for (unsigned v = 0; v < kVoices; ++v) {
        if ((voices & (1u << v)) == 0) continue;
        Voice& x = voice(core, v);
        if (x.phase != Phase::Off) {
            x.phase = Phase::Release;
            x.envCounter = 0;
        }
    }
}

std::uint16_t Spu2::envx(unsigned core, unsigned v) const
{
    const Voice& x = voices_[(core & 1) * kVoices + (v % kVoices)];
    return x.phase == Phase::Off ? 0 : static_cast<std::uint16_t>(x.level);
}

unsigned Spu2::activeVoices() const noexcept
{
    unsigned n = 0;
    for (const auto& x : voices_)
        if (x.phase != Phase::Off) ++n;
    return n;
}

void Spu2::stepEnvelope(unsigned core, unsigned v, Voice& x)
{
    const std::uint16_t adsr1 = reg(core, v, reg::kAdsr1, 0);
    const std::uint16_t adsr2 = reg(core, v, reg::kAdsr2, 0);
    Step s{1, 0};
    switch (x.phase) {
    case Phase::Attack:
        s = envelopeStep((adsr1 >> 8) & 0x7F, false, (adsr1 & 0x8000) != 0, x.level);
        break;
    case Phase::Decay:
        s = envelopeStep(((adsr1 >> 4) & 0xF) << 2, true, true, x.level);
        break;
    case Phase::Sustain:
        s = envelopeStep((adsr2 >> 6) & 0x7F, (adsr2 & 0x4000) != 0, (adsr2 & 0x8000) != 0, x.level);
        break;
    case Phase::Release:
        s = envelopeStep((adsr2 & 0x1F) << 2, true, (adsr2 & 0x20) != 0, x.level);
        break;
    case Phase::Off:
        return;
    }
    if (++x.envCounter < s.cycles) return;
    x.envCounter = 0;
    x.level = std::clamp(x.level + s.step, 0, 0x7FFF);
    switch (x.phase) {
    case Phase::Attack:
        if (x.level >= 0x7FFF) x.phase = Phase::Decay;
        break;
    case Phase::Decay:
        if (x.level <= static_cast<std::int32_t>(((adsr1 & 0xF) + 1) * 0x800)) x.phase = Phase::Sustain;
        break;
    case Phase::Release:
        if (x.level == 0) x.phase = Phase::Off;
        break;
    default:
        break;
    }
}

std::int16_t Spu2::nextSample(unsigned core, unsigned v, Voice& x)
{
    const std::int32_t frac = static_cast<std::int32_t>(x.counter & 0xFFF);
    const std::int32_t s = x.last + (x.current - x.last) * frac / 0x1000;
    std::uint32_t pitch = reg(core, v, reg::kPitch, 0);
    if (pitch > 0x3FFF) pitch = 0x3FFF;
    x.counter += pitch;
    while (x.counter >= 0x1000) {
        x.counter -= 0x1000;
        x.last = x.current;
        if (++x.index >= 28) {
            // End of the block: its flags decide where the voice goes next.
            if (x.flags & 1) {
                endx_[core] |= 1u << v;
                x.addr = x.loop;
                if ((x.flags & 2) == 0) { // loop end without repeat: release, envelope 0
                    x.phase = Phase::Release;
                    x.level = 0;
                }
            } else {
                x.addr += 16;
            }
            loadBlock(core, v, x);
        }
        x.current = x.block[x.index];
    }
    return static_cast<std::int16_t>(s);
}

void Spu2::render(std::size_t frames, std::vector<std::int16_t>& out)
{
    std::int32_t mvol[2][2];
    std::uint32_t mixL[2], mixR[2];
    for (unsigned c = 0; c < 2; ++c) {
        mvol[c][0] = fixedVolume(sd_.param(static_cast<std::uint16_t>((reg::kMVolL << 8) | 0x80 | c)).value_or(0x3FFF));
        mvol[c][1] = fixedVolume(sd_.param(static_cast<std::uint16_t>((reg::kMVolR << 8) | 0x80 | c)).value_or(0x3FFF));
        mixL[c] = sd_.switchValue(static_cast<std::uint16_t>((reg::kVMixL << 8) | c)).value_or(0xFFFFFF);
        mixR[c] = sd_.switchValue(static_cast<std::uint16_t>((reg::kVMixR << 8) | c)).value_or(0xFFFFFF);
    }
    // Voice volumes are read once per render call.
    for (unsigned c = 0; c < 2; ++c)
        for (unsigned v = 0; v < kVoices; ++v) {
            Voice& x = voice(c, v);
            if (x.phase == Phase::Off) continue;
            const std::uint16_t l = reg(c, v, reg::kVolL, 0), r = reg(c, v, reg::kVolR, 0);
            if (((l | r) & 0x8000) && !warnedSweep_) {
                warnedSweep_ = true;
                if (log_) log_("SPU2: volume sweep requested; PLACEHOLDER, the last fixed volume is held");
            }
            if ((l & 0x8000) == 0) x.volL = fixedVolume(l);
            if ((r & 0x8000) == 0) x.volR = fixedVolume(r);
        }
    out.reserve(out.size() + frames * 2);
    for (std::size_t f = 0; f < frames; ++f) {
        std::int32_t core[2][2] = {{0, 0}, {0, 0}};
        for (unsigned c = 0; c < 2; ++c)
            for (unsigned v = 0; v < kVoices; ++v) {
                Voice& x = voice(c, v);
                if (x.phase == Phase::Off) continue;
                const std::int32_t s = nextSample(c, v, x);
                stepEnvelope(c, v, x);
                const std::int32_t e = s * x.level / 0x8000;
                if (mixL[c] & (1u << v)) core[c][0] += e * x.volL / 0x8000;
                if (mixR[c] & (1u << v)) core[c][1] += e * x.volR / 0x8000;
            }
        for (unsigned side = 0; side < 2; ++side) {
            const std::int32_t in1 = core[1][side] + core[0][side] * mvol[0][side] / 0x8000;
            const std::int32_t o = in1 * mvol[1][side] / 0x8000;
            out.push_back(static_cast<std::int16_t>(std::clamp(o, -0x8000, 0x7FFF)));
        }
    }
}

} // namespace p3fes::audio
