// MPEG-1 (ISO/IEC 11172-2) and MPEG-2 (ISO/IEC 13818-2) video decoder for the game's movies
// (docs/video-playback.md). Written from the standards; no game knowledge here.
//
// Supported: MPEG-1 I, P and B pictures; MPEG-2 main profile frame pictures with
// frame_pred_frame_dct = 1 and 4:2:0 chroma, which is what the game's MPEG-2 movies use
// (Observed: P3CTOP, P3FCT003, STAFF_ROLL_F). Anything else (field pictures, field prediction,
// dct_type, alternate scan, 4:2:2/4:4:4, scalability, D pictures) is refused with an error
// rather than decoded wrongly.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::video {

// A decoded 4:2:0 picture. Planes are width x height (luma) and width/2 x height/2 (chroma),
// with width and height rounded up to whole macroblocks; displayWidth/Height are the
// sequence header's horizontal/vertical size.
struct Picture {
    int width = 0, height = 0;
    int displayWidth = 0, displayHeight = 0;
    char type = 0; // 'I', 'P' or 'B'
    int temporalReference = 0;
    std::uint64_t decodeIndex = 0; // 0-based, in decode order
    std::vector<std::uint8_t> y, cb, cr;
};

struct SequenceInfo {
    int width = 0, height = 0;
    int frameRateCode = 0;
    bool mpeg2 = false;
    // Frames per second as a fraction (for example 30000/1001).
    int fpsNumerator = 0, fpsDenominator = 1;
};

class MpegVideoDecoder {
public:
    MpegVideoDecoder();

    // Appends elementary stream bytes; decodes every picture that is complete.
    void feed(std::span<const std::uint8_t> bytes);
    // No more input: decodes what is left and releases the last reference picture.
    void finish();

    // The next picture in display order, if one is ready.
    std::optional<Picture> takePicture();
    [[nodiscard]] std::size_t picturesReady() const noexcept { return out_.size(); }

    [[nodiscard]] const std::optional<SequenceInfo>& sequence() const noexcept { return seq_; }
    // First error; once set, decoding stops.
    [[nodiscard]] const std::string& error() const noexcept { return error_; }
    // Slices whose last macroblock did not end on the next start code (a decoding mismatch).
    [[nodiscard]] std::uint64_t sliceMismatches() const noexcept { return sliceMismatches_; }
    [[nodiscard]] std::uint64_t picturesDecoded() const noexcept { return decoded_; }

    // RGBA conversion (ITU-R BT.601, studio range, nearest chroma), alpha set to `alpha`.
    static void toRgba(const Picture& p, std::span<std::uint8_t> rgba, std::uint8_t alpha);

private:
    struct State;
    void process(bool final);
    void decodeUnit(std::span<const std::uint8_t> unit, std::uint8_t code);
    void decodePicture(std::span<const std::uint8_t> unit);
    bool fail(std::string why);

    std::vector<std::uint8_t> buf_;
    std::optional<SequenceInfo> seq_;
    std::array<std::uint8_t, 64> intraQ_{}, nonIntraQ_{};
    // MPEG-2 sequence extension values.
    bool progressiveSequence_ = true;
    // References: the newer one is held back until the next reference arrives (display order).
    std::optional<Picture> forward_, backward_;
    std::deque<Picture> out_;
    std::uint64_t decoded_ = 0;
    std::uint64_t sliceMismatches_ = 0;
    std::string error_;
};

} // namespace p3fes::video
