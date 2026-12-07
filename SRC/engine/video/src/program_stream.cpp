#include "p3fes/video/program_stream.hpp"

namespace p3fes::video {

namespace {

std::uint64_t readTimestamp(const std::uint8_t* p)
{
    return (static_cast<std::uint64_t>((p[0] >> 1) & 7) << 30) | (static_cast<std::uint64_t>(p[1]) << 22) |
           (static_cast<std::uint64_t>(p[2] >> 1) << 15) | (static_cast<std::uint64_t>(p[3]) << 7) |
           static_cast<std::uint64_t>(p[4] >> 1);
}

} // namespace

bool ProgramStream::fail(std::string why)
{
    error_ = std::move(why) + " at offset " + std::to_string(pos_);
    pos_ = data_.size();
    return false;
}

std::optional<PesPacket> ProgramStream::next()
{
    while (pos_ + 4 <= data_.size()) {
        const std::uint8_t* p = data_.data() + pos_;
        if (p[0] != 0 || p[1] != 0 || p[2] != 1) {
            bool zeros = true; // Sofdec pads files to a sector with zero bytes
            for (std::size_t i = pos_; i < data_.size() && zeros; ++i) zeros = data_[i] == 0;
            if (zeros) {
                pos_ = data_.size();
                return std::nullopt;
            }
            fail("program stream: no start code");
            return std::nullopt;
        }
        const std::uint8_t id = p[3];
        if (id == 0xB9) { // program end
            pos_ = data_.size();
            return std::nullopt;
        }
        if (id == 0xBA) { // pack header
            if (pos_ + 5 > data_.size()) break;
            if ((p[4] & 0xC0) == 0x40) {
                mpeg2_ = true;
                if (pos_ + 14 > data_.size()) break;
                pos_ += 14 + (p[13] & 7);
            } else if ((p[4] & 0xF0) == 0x20) {
                pos_ += 12;
            } else {
                fail("program stream: unknown pack header");
                return std::nullopt;
            }
            continue;
        }
        if (id < 0xBB) {
            fail("program stream: unexpected start code");
            return std::nullopt;
        }
        if (pos_ + 6 > data_.size()) break;
        const std::size_t length = (static_cast<std::size_t>(p[4]) << 8) | p[5];
        const std::size_t end = pos_ + 6 + length;
        if (end > data_.size()) {
            fail("program stream: packet runs past the end");
            return std::nullopt;
        }
        const std::size_t start = pos_ + 6;
        pos_ = end;
        if (id == 0xBB || id == 0xBE || id == 0xBF || id == 0xBC || id == 0xF0 || id == 0xF1 || id == 0xFF ||
            id == 0xF2 || id == 0xF8)
            continue; // system header, padding, private stream 2, and streams without a PES header
        PesPacket pkt;
        pkt.streamId = id;
        std::size_t q = start;
        if (q < end && (data_[q] & 0xC0) == 0x80) { // MPEG-2 PES header
            if (q + 3 > end) return fail("program stream: short PES header"), std::nullopt;
            const std::uint8_t flags = data_[q + 1];
            const std::size_t hdr = data_[q + 2];
            if (q + 3 + hdr > end) return fail("program stream: PES header past the packet"), std::nullopt;
            if ((flags & 0x80) && hdr >= 5) pkt.pts = readTimestamp(&data_[q + 3]);
            q += 3 + hdr;
        } else { // MPEG-1 packet header
            while (q < end && data_[q] == 0xFF) ++q; // stuffing
            if (q < end && (data_[q] & 0xC0) == 0x40) q += 2; // STD buffer
            if (q >= end) return fail("program stream: short packet header"), std::nullopt;
            if ((data_[q] & 0xF0) == 0x20) {
                if (q + 5 > end) return fail("program stream: short PTS"), std::nullopt;
                pkt.pts = readTimestamp(&data_[q]);
                q += 5;
            } else if ((data_[q] & 0xF0) == 0x30) {
                if (q + 10 > end) return fail("program stream: short PTS/DTS"), std::nullopt;
                pkt.pts = readTimestamp(&data_[q]);
                q += 10;
            } else if (data_[q] == 0x0F) {
                ++q;
            } else {
                return fail("program stream: bad packet header"), std::nullopt;
            }
        }
        pkt.payload = data_.subspan(q, end - q);
        return pkt;
    }
    if (pos_ < data_.size()) {
        // Trailing bytes shorter than a header: Sofdec pads files to a sector; accept zero padding.
        for (std::size_t i = pos_; i < data_.size(); ++i)
            if (data_[i] != 0) {
                fail("program stream: truncated");
                return std::nullopt;
            }
        pos_ = data_.size();
    }
    return std::nullopt;
}

std::vector<std::uint8_t> ProgramStream::collect(std::span<const std::uint8_t> data, std::uint8_t streamId,
                                                 std::string* error)
{
    ProgramStream ps(data);
    std::vector<std::uint8_t> out;
    while (auto pkt = ps.next())
        if (pkt->streamId == streamId) out.insert(out.end(), pkt->payload.begin(), pkt->payload.end());
    if (error) *error = ps.error();
    return out;
}

} // namespace p3fes::video
