// State of the IOP sound library (libsd) as its API exposes it (docs/sound-replacement.md).
//
// The game's EE code reaches libsd through libsdr remote calls; the native libsdr hands those
// calls to this class. It keeps the values the game sets through the libsd API, with the entry
// encoding of the public libsd headers (core in bit 0, voice in bits 1-5, register in bits 8-15).
//
// Playback: an attached VoicePlayback (the SPU2 voice engine, spu2.hpp) receives key-on and
// key-off and answers ENDX and ENVX. Without one, key switches are only recorded and values that
// only playback produces (envelope, current volume, end flags) are refused rather than invented.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::audio {

// Register numbers (bits 8-15 of an entry), from the public libsd headers.
namespace reg {
constexpr std::uint16_t kVolL = 0x00, kVolR = 0x01, kPitch = 0x02, kAdsr1 = 0x03, kAdsr2 = 0x04, kEnvX = 0x05,
                        kVolXL = 0x06, kVolXR = 0x07;                     // voice parameters
constexpr std::uint16_t kMMix = 0x08, kMVolL = 0x09, kMVolR = 0x0A, kEVolL = 0x0B, kEVolR = 0x0C, kAVolL = 0x0D,
                        kAVolR = 0x0E, kBVolL = 0x0F, kBVolR = 0x10, kMVolXL = 0x11, kMVolXR = 0x12; // core
constexpr std::uint16_t kPmon = 0x13, kNon = 0x14, kKon = 0x15, kKoff = 0x16, kEndX = 0x17, kVMixL = 0x18,
                        kVMixEL = 0x19, kVMixR = 0x1A, kVMixER = 0x1B;  // switches
constexpr std::uint16_t kEsa = 0x1C, kEea = 0x1D, kTsa = 0x1E, kIrqa = 0x1F, kSsa = 0x20, kLsax = 0x21,
                        kNax = 0x22;                                    // addresses
} // namespace reg

// sceSdEffectAttr as the public libsd headers define it (core passed separately).
struct EffectAttr {
    std::uint32_t mode = 0; // 0-9 effect type; bit 8 = also clear the effect work area
    std::int16_t depthL = 0, depthR = 0;
    std::uint32_t delay = 0, feedback = 0;
};

// What plays the voices: told about key-on/off, asked for the values playback produces.
class VoicePlayback {
public:
    virtual ~VoicePlayback() = default;
    virtual void keyOn(unsigned core, std::uint32_t voices) = 0;
    virtual void keyOff(unsigned core, std::uint32_t voices) = 0;
    [[nodiscard]] virtual std::uint32_t endx(unsigned core) const = 0;
    [[nodiscard]] virtual std::uint16_t envx(unsigned core, unsigned voice) const = 0;
};

class Libsd {
public:
    // Each call returns an error text, or nothing on success; getters fill `value`.
    using Error = std::optional<std::string>;

    Error setParam(std::uint16_t entry, std::uint16_t value);
    Error getParam(std::uint16_t entry, std::uint16_t& value) const;
    Error setSwitch(std::uint16_t entry, std::uint32_t value);
    Error getSwitch(std::uint16_t entry, std::uint32_t& value) const;
    Error setAddr(std::uint16_t entry, std::uint32_t value);
    Error getAddr(std::uint16_t entry, std::uint32_t& value) const;
    // Core attributes: entry = attribute (2 effect, 4 IRQ, 6 mute, 8 noise clock, 0xA S/PDIF) | core.
    Error setCoreAttr(std::uint16_t entry, std::uint16_t value);
    Error getCoreAttr(std::uint16_t entry, std::uint16_t& value) const;

    // Effect attributes per core. PLACEHOLDER: stored only; no effect is applied, and the
    // work-area clear (mode bit 8) is recorded but there is no sound memory to clear yet.
    Error setEffectAttr(unsigned core, const EffectAttr& attr);
    [[nodiscard]] const std::optional<EffectAttr>& effectAttr(unsigned core) const noexcept { return effect_[core & 1]; }

    void setPlayback(VoicePlayback* playback) noexcept { playback_ = playback; }
    // A stored value, or nothing when never set (for the voice engine).
    [[nodiscard]] std::optional<std::uint16_t> param(std::uint16_t entry) const
    {
        const auto it = params_.find(entry);
        return it == params_.end() ? std::nullopt : std::optional<std::uint16_t>(it->second);
    }
    [[nodiscard]] std::optional<std::uint32_t> addr(std::uint16_t entry) const
    {
        const auto it = addrs_.find(entry);
        return it == addrs_.end() ? std::nullopt : std::optional<std::uint32_t>(it->second);
    }
    [[nodiscard]] std::optional<std::uint32_t> switchValue(std::uint16_t entry) const
    {
        const auto it = switches_.find(entry);
        return it == switches_.end() ? std::nullopt : std::optional<std::uint32_t>(it->second);
    }

    // Voices keyed on and not keyed off since, per core (bit = voice). Bookkeeping only.
    [[nodiscard]] std::uint32_t keyedOn(unsigned core) const noexcept { return keyed_[core & 1]; }

    static constexpr std::uint32_t kSpuRamSize = 2u * 1024 * 1024; // SPU2 sound memory, bytes

    // sceSdVoiceTrans (ps2sdk voice.c, reference only). Implemented: DMA write (mode 0,
    // SD_TRANS_WRITE | SD_TRANS_MODE_DMA), IOP memory -> sound memory. The channel is masked to 0/1
    // as libsd does. The hardware moves whole 64-byte blocks (block count (size + 63) / 64 in the
    // DMA register), so that many bytes are copied from `iop`, which must hold them; `result` is
    // `size` as passed, what libsd returns. Decision: the transfer completes inside the call (no
    // DMA timing), so the channel is never busy. Reads, IO mode and a range past the end of sound
    // memory are errors here (libsd would truncate high address bits; not modelled).
    Error voiceTrans(std::int16_t channel, std::uint16_t mode, std::span<const std::uint8_t> iop, std::uint32_t spuAddr,
                     std::uint32_t size, std::int32_t& result);
    // sceSdVoiceTransStatus with flag 1 (wait): 1 once the channel's transfer is complete, which is
    // always the case here. Flag 0 (poll) is an error: its completion-flag handshake is not modelled.
    Error voiceTransStatus(std::int16_t channel, std::int16_t flag, std::uint32_t& result) const;
    // SPU2 sound memory (2 MB), as the transfers left it.
    [[nodiscard]] std::span<const std::uint8_t> soundMemory() const noexcept { return spuRam_; }
    [[nodiscard]] std::uint64_t bytesTransferred() const noexcept { return transferred_; }

private:
    std::vector<std::uint8_t> spuRam_ = std::vector<std::uint8_t>(kSpuRamSize);
    std::uint64_t transferred_ = 0;
    std::map<std::uint16_t, std::uint16_t> params_;
    std::map<std::uint16_t, std::uint32_t> switches_;
    std::map<std::uint16_t, std::uint32_t> addrs_;
    std::map<std::uint16_t, std::uint16_t> coreAttrs_;
    std::uint32_t keyed_[2] = {0, 0};
    std::optional<EffectAttr> effect_[2];
    VoicePlayback* playback_ = nullptr;
};

} // namespace p3fes::audio
