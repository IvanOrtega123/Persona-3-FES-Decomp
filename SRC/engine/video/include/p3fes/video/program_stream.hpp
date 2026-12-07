// MPEG program stream (ISO/IEC 11172-1 and 13818-1) demultiplexer for Sofdec SFD files
// (docs/video-playback.md). No game knowledge here.
//
// An SFD file is an MPEG-1 (or MPEG-2) program stream: pack headers (0xBA), a system header
// (0xBB), padding (0xBE), private stream 2 (0xBF, Sofdec's own information), one video stream
// (0xE0) and one audio stream (0xC0) that carries ADX, not MPEG audio.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::video {

struct PesPacket {
    std::uint8_t streamId = 0;
    std::optional<std::uint64_t> pts; // 90 kHz
    std::span<const std::uint8_t> payload;
};

class ProgramStream {
public:
    explicit ProgramStream(std::span<const std::uint8_t> data) : data_(data) {}

    // The next PES packet of any stream, or nothing at the end. Pack and system headers and
    // padding are skipped. Malformed input sets error() and ends the stream.
    std::optional<PesPacket> next();

    [[nodiscard]] const std::string& error() const noexcept { return error_; }
    [[nodiscard]] bool mpeg2() const noexcept { return mpeg2_; }

    // Concatenated payload of every packet of one stream (for example 0xE0, the video).
    static std::vector<std::uint8_t> collect(std::span<const std::uint8_t> data, std::uint8_t streamId,
                                             std::string* error = nullptr);

private:
    bool fail(std::string why);

    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    bool mpeg2_ = false;
    std::string error_;
};

} // namespace p3fes::video
