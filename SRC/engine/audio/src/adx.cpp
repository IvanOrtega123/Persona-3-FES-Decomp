#include "p3fes/sound/adx.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace p3fes::sound {

namespace {

constexpr std::size_t kBlockBytes = 18;
constexpr unsigned kBlockSamples = 32;
constexpr int kCoefBits = 12;

std::uint32_t be16(const std::uint8_t* p) { return (static_cast<std::uint32_t>(p[0]) << 8) | p[1]; }
std::uint32_t be32(const std::uint8_t* p) { return (be16(p) << 16) | be16(p + 2); }

bool fail(std::string* error, const char* why)
{
    if (error) *error = why;
    return false;
}

} // namespace

std::optional<AdxHeader> parseAdxHeader(std::span<const std::uint8_t> d, std::string* error)
{
    if (d.size() < 0x14) return fail(error, "ADX: shorter than its header"), std::nullopt;
    if (be16(d.data()) != 0x8000) return fail(error, "ADX: no 0x8000 signature"), std::nullopt;
    AdxHeader h;
    h.dataOffset = be16(&d[2]) + 4;
    if (d[4] != 3) return fail(error, "ADX: encoding type is not 3"), std::nullopt;
    if (d[5] != kBlockBytes || d[6] != 4) return fail(error, "ADX: not 18-byte blocks of 4-bit samples"), std::nullopt;
    h.channels = d[7];
    if (h.channels < 1 || h.channels > 2) return fail(error, "ADX: channel count not 1 or 2"), std::nullopt;
    h.sampleRate = be32(&d[8]);
    if (h.sampleRate < 1000 || h.sampleRate > 192000) return fail(error, "ADX: bad sample rate"), std::nullopt;
    h.totalSamples = be32(&d[0x0C]);
    h.cutoff = be16(&d[0x10]);
    h.version = d[0x12];
    if (d[0x13] != 0) return fail(error, "ADX: encrypted stream (flag byte 0x13 set)"), std::nullopt;
    if (d.size() < h.dataOffset) return fail(error, "ADX: shorter than its header"), std::nullopt;
    if (h.dataOffset < 6 || std::memcmp(&d[h.dataOffset - 6], "(c)CRI", 6) != 0)
        return fail(error, "ADX: no (c)CRI before the data"), std::nullopt;
    // Loop data: version 3 at 0x18, version 4 at 0x24 (flag word, then sample positions).
    const std::size_t loopAt = h.version == 3 ? 0x18 : (h.version == 4 ? 0x24 : 0);
    if (loopAt != 0 && h.dataOffset >= loopAt + 0x18 && be32(&d[loopAt]) != 0) {
        h.loops = true;
        h.loopStart = be32(&d[loopAt + 0x08]);
        h.loopEnd = be32(&d[loopAt + 0x10]);
    }
    return h;
}

void AdxDecoder::feed(std::span<const std::uint8_t> bytes)
{
    if (ended_ || !error_.empty()) return;
    pending_.insert(pending_.end(), bytes.begin(), bytes.end());
    std::size_t pos = 0;
    if (!header_) {
        if (pending_.size() < 4) return;
        if (be16(pending_.data()) != 0x8000) {
            error_ = "ADX: no 0x8000 signature";
            return;
        }
        if (pending_.size() < be16(&pending_[2]) + 4u) return; // header not complete yet
        header_ = parseAdxHeader(pending_, &error_);
        if (!header_) return;
        const double a = std::sqrt(2.0) - std::cos(2.0 * 3.14159265358979323846 * header_->cutoff / header_->sampleRate);
        const double b = std::sqrt(2.0) - 1.0;
        const double c = (a - std::sqrt((a + b) * (a - b))) / b;
        coef1_ = static_cast<int>(std::lrint(c * 2.0 * (1 << kCoefBits)));
        coef2_ = static_cast<int>(std::lrint(-(c * c) * (1 << kCoefBits)));
        pos = header_->dataOffset;
    }
    const std::size_t group = kBlockBytes * header_->channels;
    while (!ended_ && pending_.size() - pos >= group) {
        // A block whose scale has the top bit set ends the stream (the footer).
        if (pending_[pos] & 0x80) {
            ended_ = true;
            break;
        }
        decodeGroup(&pending_[pos]);
        pos += group;
    }
    if (!ended_ && pending_.size() - pos >= 2 && (pending_[pos] & 0x80)) ended_ = true;
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(std::min(pos, pending_.size())));
    if (ended_) pending_.clear();
}

void AdxDecoder::decodeGroup(const std::uint8_t* blocks)
{
    const unsigned ch = header_->channels;
    const std::size_t base = out_.size();
    out_.resize(base + static_cast<std::size_t>(kBlockSamples) * ch);
    for (unsigned c = 0; c < ch; ++c) {
        const std::uint8_t* b = blocks + c * kBlockBytes;
        const int scale = static_cast<int>(be16(b));
        int s1 = hist1_[c], s2 = hist2_[c];
        for (unsigned i = 0; i < kBlockSamples; ++i) {
            const std::uint8_t byte = b[2 + i / 2];
            int d = (i & 1) ? (byte & 0x0F) : (byte >> 4); // high nibble first
            if (d & 8) d -= 16;
            int s0 = d * scale + ((coef1_ * s1 + coef2_ * s2) >> kCoefBits);
            s0 = std::clamp(s0, -32768, 32767);
            s2 = s1;
            s1 = s0;
            out_[base + static_cast<std::size_t>(i) * ch + c] = static_cast<std::int16_t>(s0);
        }
        hist1_[c] = s1;
        hist2_[c] = s2;
    }
    frames_ += kBlockSamples;
}

std::vector<std::int16_t> AdxDecoder::take()
{
    std::vector<std::int16_t> v;
    v.swap(out_);
    return v;
}

} // namespace p3fes::sound
