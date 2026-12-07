// The native audio mixer (docs/audio-output.md): every sound the port makes is a stream of
// 16-bit PCM pushed into it; the mixer resamples each stream to 48 kHz stereo, adds them and
// hands blocks to the sinks (WAV capture, the host audio device). It is clocked by the caller,
// in guest time, so what it produces follows the game even when emulation is slower or faster
// than real time. No game knowledge here.
#pragma once

#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace p3fes::sound {

constexpr std::uint32_t kOutputRate = 48000;

// One source of PCM: a movie's audio track, a CRI player channel pair, a group of SPU2 voices.
class PcmStream {
public:
    PcmStream(std::string name, unsigned channels, std::uint32_t rate);

    // Interleaved samples, `channels` per frame. The rate can change between pushes.
    void push(std::span<const std::int16_t> samples);
    void setRate(std::uint32_t rate) { rate_ = rate; }
    // 0..1 for each output side.
    void setVolume(float left, float right)
    {
        volL_ = left;
        volR_ = right;
    }
    // No more data: the mixer drops the stream once it has played what it holds.
    void close() { closed_ = true; }
    // Drops what is queued (a stop).
    void clear()
    {
        queue_.clear();
        pos_ = 0;
    }

    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] std::size_t framesQueued() const noexcept { return queue_.size() / channels_; }
    [[nodiscard]] bool closed() const noexcept { return closed_; }
    [[nodiscard]] std::uint64_t underruns() const noexcept { return underruns_; }
    [[nodiscard]] unsigned channels() const noexcept { return channels_; }

    // Adds `frames` output frames of this stream into `mix` (stereo, interleaved). Returns false
    // when the stream ran dry before the end (counted as an underrun unless closed).
    bool mixInto(std::span<float> mix, std::size_t frames);

private:
    std::string name_;
    unsigned channels_;
    std::uint32_t rate_;
    float volL_ = 1.0f, volR_ = 1.0f;
    std::deque<std::int16_t> queue_;
    double pos_ = 0; // fractional frame position into queue_
    bool closed_ = false;
    bool started_ = false;
    std::uint64_t underruns_ = 0;
};

class Mixer {
public:
    using Sink = std::function<void(std::span<const std::int16_t> stereo)>;

    std::shared_ptr<PcmStream> open(std::string name, unsigned channels, std::uint32_t rate);
    void addSink(Sink sink) { sinks_.push_back(std::move(sink)); }

    // Produces output up to guest time `seconds` (from the start of the run).
    void advanceTo(double seconds);
    // Produces exactly `frames` more output frames.
    void render(std::size_t frames);

    [[nodiscard]] std::uint64_t framesRendered() const noexcept { return rendered_; }
    [[nodiscard]] std::size_t streams() const noexcept { return streams_.size(); }
    // Peak absolute output sample so far (0..32767), for reports.
    [[nodiscard]] int peak() const noexcept { return peak_; }

private:
    std::vector<std::shared_ptr<PcmStream>> streams_;
    std::vector<Sink> sinks_;
    std::uint64_t rendered_ = 0;
    std::vector<float> mix_;
    std::vector<std::int16_t> out_;
    int peak_ = 0;
};

// 16-bit stereo 48 kHz WAV file, header kept valid after every write.
class WavWriter {
public:
    explicit WavWriter(const std::string& path);
    ~WavWriter();
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    [[nodiscard]] bool ok() const noexcept { return file_ != nullptr; }
    void write(std::span<const std::int16_t> stereo);

private:
    void patchHeader();
    std::FILE* file_ = nullptr;
    std::uint32_t dataBytes_ = 0;
};

} // namespace p3fes::sound
