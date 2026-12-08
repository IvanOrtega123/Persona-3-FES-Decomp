// SPU2 voice engine: plays the 48 voices (2 cores x 24) from sound memory with the register values
// libsd holds (docs/audio-output.md, "SPU2 voices"). It renders 48 kHz stereo; the harness pushes
// it into the mixer. Hardware behaviour from public documentation (psx-spx's SPU chapter, which the
// SPU2 voices follow); no PCSX2 code.
//
// Implemented: ADPCM blocks (16 bytes, 28 samples; shift/filter byte, flag byte: bit 0 loop end,
// bit 1 repeat, bit 2 loop start), pitch as a 4.12 step at 48 kHz (clamped to 0x3FFF), the ADSR
// envelope (attack, decay to the sustain level, sustain, release; linear and exponential modes),
// fixed voice volumes (bit 15 clear), ENDX, the dry mix switches (VMIXL/VMIXR) and core master
// volume.
//
// Decisions (not exact hardware): linear interpolation between samples instead of the SPU's
// 4-point Gaussian table; core 0's dry output is added into core 1's before core 1's master
// volume (on hardware core 0 feeds core 1's input through its own mixing volumes); a switch or
// master volume never written counts as all voices on / full volume.
// PLACEHOLDER: volume sweeps (bit 15 set) hold the last fixed volume; pitch modulation, noise,
// reverb (effects) and the IRQ address are not modelled.
#pragma once

#include "p3fes/audio/libsd.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::audio {

class Spu2 final : public VoicePlayback {
public:
    static constexpr std::uint32_t kRate = 48000;
    static constexpr unsigned kVoices = 24;

    explicit Spu2(Libsd& sd, std::function<void(const std::string&)> log = {});
    ~Spu2() override;
    Spu2(const Spu2&) = delete;
    Spu2& operator=(const Spu2&) = delete;

    void keyOn(unsigned core, std::uint32_t voices) override;
    void keyOff(unsigned core, std::uint32_t voices) override;
    [[nodiscard]] std::uint32_t endx(unsigned core) const override { return endx_[core & 1]; }
    [[nodiscard]] std::uint16_t envx(unsigned core, unsigned voice) const override;

    // Renders `frames` frames of 48 kHz stereo, appended to `out` (interleaved).
    void render(std::size_t frames, std::vector<std::int16_t>& out);
    // Voices currently playing (envelope not finished), both cores.
    [[nodiscard]] unsigned activeVoices() const noexcept;

    // ADPCM: decodes one 16-byte block into 28 samples with the two previous samples (updated).
    static void decodeBlock(const std::uint8_t* block, std::int16_t out[28], std::int32_t& prev1, std::int32_t& prev2);

    enum class Phase : std::uint8_t { Off, Attack, Decay, Sustain, Release };

private:
    struct Voice {
        Phase phase = Phase::Off;
        std::int32_t level = 0;      // envelope, 0..0x7FFF
        std::uint32_t envCounter = 0;
        std::uint32_t addr = 0;      // current block (bytes)
        std::uint32_t loop = 0;      // loop address (bytes)
        std::uint32_t counter = 0;   // 4.12 position within the decoded block
        unsigned index = 0;          // sample within the block
        std::array<std::int16_t, 28> block{};
        std::int32_t prev1 = 0, prev2 = 0;
        std::int16_t last = 0, current = 0;
        std::uint8_t flags = 0;
        std::int32_t volL = 0, volR = 0;
    };
    Voice& voice(unsigned core, unsigned v) { return voices_[core * kVoices + v]; }
    void loadBlock(unsigned core, unsigned v, Voice& x);
    void stepEnvelope(unsigned core, unsigned v, Voice& x);
    std::int16_t nextSample(unsigned core, unsigned v, Voice& x);
    std::uint16_t reg(unsigned core, unsigned v, std::uint16_t r, std::uint16_t fallback) const;

    Libsd& sd_;
    std::function<void(const std::string&)> log_;
    std::array<Voice, 2 * kVoices> voices_{};
    std::uint32_t endx_[2] = {0, 0};
    bool warnedSweep_ = false;
};

} // namespace p3fes::audio
