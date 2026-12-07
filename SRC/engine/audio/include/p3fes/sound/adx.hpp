// CRI ADX ADPCM decoder (docs/audio-output.md). Format facts from public descriptions of ADX
// (multimedia.cx wiki, FFmpeg's adx.c/adxdec.c, used as references only): no game knowledge.
//
// Supported: encoding type 3 (fixed second-order prediction), 18-byte blocks of 4-bit samples,
// 1 or 2 channels, header versions 3 and 4, unencrypted. Other encodings and encrypted streams
// are refused with an error.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::sound {

struct AdxHeader {
    std::uint32_t dataOffset = 0; // first block, from the start of the stream
    unsigned channels = 0;
    std::uint32_t sampleRate = 0;
    std::uint32_t totalSamples = 0; // per channel, as the header states
    unsigned cutoff = 0;            // high-pass frequency the predictor is derived from
    unsigned version = 0;
    // Loop (version 3 and 4 headers that carry one); samples per channel.
    bool loops = false;
    std::uint32_t loopStart = 0, loopEnd = 0;
};

// Parses an ADX header; nothing (and `error`) when the data is not a supported ADX stream or is
// shorter than its header.
std::optional<AdxHeader> parseAdxHeader(std::span<const std::uint8_t> data, std::string* error = nullptr);

// Streaming decoder: bytes in, interleaved signed 16-bit samples out.
class AdxDecoder {
public:
    // Appends stream bytes (the header first). Decodes every whole block group available.
    void feed(std::span<const std::uint8_t> bytes);

    [[nodiscard]] const std::optional<AdxHeader>& header() const noexcept { return header_; }
    // Decoded samples not yet taken, interleaved by channel.
    std::vector<std::int16_t> take();
    [[nodiscard]] bool ended() const noexcept { return ended_; }
    [[nodiscard]] const std::string& error() const noexcept { return error_; }
    [[nodiscard]] std::uint64_t framesDecoded() const noexcept { return frames_; }

private:
    void decodeGroup(const std::uint8_t* blocks);

    std::vector<std::uint8_t> pending_;
    std::optional<AdxHeader> header_;
    int coef1_ = 0, coef2_ = 0;
    int hist1_[2] = {0, 0}, hist2_[2] = {0, 0};
    std::vector<std::int16_t> out_;
    std::uint64_t frames_ = 0;
    bool ended_ = false;
    std::string error_;
};

} // namespace p3fes::sound
