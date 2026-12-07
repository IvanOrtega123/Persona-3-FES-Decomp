#include "p3fes/sound/mixer.hpp"

#include <algorithm>
#include <cmath>

namespace p3fes::sound {

PcmStream::PcmStream(std::string name, unsigned channels, std::uint32_t rate)
    : name_(std::move(name)), channels_(channels == 0 ? 1 : channels), rate_(rate == 0 ? kOutputRate : rate)
{
}

void PcmStream::push(std::span<const std::int16_t> samples)
{
    queue_.insert(queue_.end(), samples.begin(), samples.end() - static_cast<std::ptrdiff_t>(samples.size() % channels_));
}

bool PcmStream::mixInto(std::span<float> mix, std::size_t frames)
{
    const double step = static_cast<double>(rate_) / kOutputRate;
    const std::size_t have = framesQueued();
    std::size_t i = 0;
    auto sample = [&](std::size_t frame, unsigned c) -> float {
        return static_cast<float>(queue_[frame * channels_ + (c < channels_ ? c : 0)]);
    };
    for (; i < frames; ++i) {
        const auto f0 = static_cast<std::size_t>(pos_);
        if (f0 + 1 >= have) break; // linear interpolation needs the next frame
        const auto t = static_cast<float>(pos_ - static_cast<double>(f0));
        const float l = sample(f0, 0) + (sample(f0 + 1, 0) - sample(f0, 0)) * t;
        const float r = sample(f0, 1) + (sample(f0 + 1, 1) - sample(f0, 1)) * t;
        mix[i * 2] += l * volL_;
        mix[i * 2 + 1] += r * volR_;
        pos_ += step;
    }
    // Drop consumed frames.
    const auto consumed = std::min(static_cast<std::size_t>(pos_), have);
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(consumed * channels_));
    pos_ -= static_cast<double>(consumed);
    if (i > 0 || have > 0) started_ = true;
    if (i < frames) {
        if (!closed_ && started_) ++underruns_;
        return false;
    }
    return true;
}

std::shared_ptr<PcmStream> Mixer::open(std::string name, unsigned channels, std::uint32_t rate)
{
    auto s = std::make_shared<PcmStream>(std::move(name), channels, rate);
    streams_.push_back(s);
    return s;
}

void Mixer::advanceTo(double seconds)
{
    const auto target = static_cast<std::uint64_t>(std::max(0.0, seconds) * kOutputRate);
    if (target > rendered_) render(static_cast<std::size_t>(target - rendered_));
}

void Mixer::render(std::size_t frames)
{
    constexpr std::size_t kChunk = 4096;
    while (frames > 0) {
        const std::size_t n = std::min(frames, kChunk);
        mix_.assign(n * 2, 0.0f);
        for (auto& s : streams_) s->mixInto(mix_, n);
        // A closed stream that has played everything, or one only the mixer still holds, goes.
        std::erase_if(streams_, [](const std::shared_ptr<PcmStream>& s) {
            return (s->closed() && s->framesQueued() < 2) || (s.use_count() == 1 && s->framesQueued() < 2);
        });
        out_.resize(n * 2);
        for (std::size_t i = 0; i < n * 2; ++i) {
            const int v = static_cast<int>(std::lrint(std::clamp(mix_[i], -32768.0f, 32767.0f)));
            out_[i] = static_cast<std::int16_t>(v);
            peak_ = std::max(peak_, std::abs(v));
        }
        for (auto& sink : sinks_) sink(out_);
        rendered_ += n;
        frames -= n;
    }
}

namespace {
void put16(std::FILE* f, std::uint16_t v)
{
    const std::uint8_t b[2] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8)};
    std::fwrite(b, 1, 2, f);
}
void put32(std::FILE* f, std::uint32_t v)
{
    put16(f, static_cast<std::uint16_t>(v));
    put16(f, static_cast<std::uint16_t>(v >> 16));
}
} // namespace

WavWriter::WavWriter(const std::string& path)
{
    file_ = std::fopen(path.c_str(), "wb");
    if (file_) patchHeader();
}

WavWriter::~WavWriter()
{
    if (file_) std::fclose(file_);
}

void WavWriter::patchHeader()
{
    std::fseek(file_, 0, SEEK_SET);
    std::fwrite("RIFF", 1, 4, file_);
    put32(file_, 36 + dataBytes_);
    std::fwrite("WAVEfmt ", 1, 8, file_);
    put32(file_, 16);
    put16(file_, 1);
    put16(file_, 2);
    put32(file_, kOutputRate);
    put32(file_, kOutputRate * 4);
    put16(file_, 4);
    put16(file_, 16);
    std::fwrite("data", 1, 4, file_);
    put32(file_, dataBytes_);
    std::fseek(file_, 0, SEEK_END);
}

void WavWriter::write(std::span<const std::int16_t> stereo)
{
    if (!file_) return;
    for (std::int16_t s : stereo) put16(file_, static_cast<std::uint16_t>(s));
    dataBytes_ += static_cast<std::uint32_t>(stereo.size() * 2);
    patchHeader();
}

} // namespace p3fes::sound
