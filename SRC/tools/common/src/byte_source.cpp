#include "p3fes/io/byte_source.hpp"

#include <cstring>
#include <limits>

namespace p3fes::io {

std::vector<std::uint8_t> ByteSource::readVector(std::uint64_t offset, std::size_t length) const
{
    std::vector<std::uint8_t> out(length);
    read(offset, out);
    return out;
}

void MemorySource::read(std::uint64_t offset, std::span<std::uint8_t> dst) const
{
    if (!rangeFits(offset, dst.size(), data_.size())) {
        throw IoError("memory read out of range");
    }
    if (!dst.empty()) {
        std::memcpy(dst.data(), data_.data() + static_cast<std::size_t>(offset), dst.size());
    }
}

FileSource::FileSource(const std::filesystem::path& path) : label_(path.string())
{
    stream_.open(path, std::ios::binary | std::ios::in);
    if (!stream_) {
        throw IoError("cannot open for reading: " + label_);
    }
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) {
        throw IoError("cannot stat: " + label_ + ": " + ec.message());
    }
    size_ = sz;
}

void FileSource::read(std::uint64_t offset, std::span<std::uint8_t> dst) const
{
    if (!rangeFits(offset, dst.size(), size_)) {
        throw IoError("file read out of range: " + label_);
    }
    if (dst.empty()) {
        return;
    }
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        throw IoError("file offset too large for this platform: " + label_);
    }
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    stream_.read(reinterpret_cast<char*>(dst.data()), static_cast<std::streamsize>(dst.size()));
    if (stream_.gcount() != static_cast<std::streamsize>(dst.size())) {
        throw IoError("short read: " + label_);
    }
}

SubSource::SubSource(const ByteSource& parent, std::uint64_t base, std::uint64_t length)
    : parent_(&parent), base_(base), length_(length)
{
    if (!rangeFits(base, length, parent.size())) {
        throw FormatError("sub-range extends past the end of its parent");
    }
}

void SubSource::read(std::uint64_t offset, std::span<std::uint8_t> dst) const
{
    if (!rangeFits(offset, dst.size(), length_)) {
        throw IoError("sub-range read out of range");
    }
    parent_->read(base_ + offset, dst);
}

namespace {
void requireField(std::span<const std::uint8_t> b, std::size_t at, std::size_t width)
{
    if (!rangeFits(at, width, b.size())) {
        throw FormatError("field read out of range");
    }
}
} // namespace

std::uint16_t loadLe16(std::span<const std::uint8_t> b, std::size_t at)
{
    requireField(b, at, 2);
    return static_cast<std::uint16_t>(b[at] | (b[at + 1] << 8));
}

std::uint32_t loadLe32(std::span<const std::uint8_t> b, std::size_t at)
{
    requireField(b, at, 4);
    return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8) |
           (static_cast<std::uint32_t>(b[at + 2]) << 16) |
           (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

std::uint16_t loadBe16(std::span<const std::uint8_t> b, std::size_t at)
{
    requireField(b, at, 2);
    return static_cast<std::uint16_t>((b[at] << 8) | b[at + 1]);
}

std::uint32_t loadBe32(std::span<const std::uint8_t> b, std::size_t at)
{
    requireField(b, at, 4);
    return (static_cast<std::uint32_t>(b[at]) << 24) | (static_cast<std::uint32_t>(b[at + 1]) << 16) |
           (static_cast<std::uint32_t>(b[at + 2]) << 8) | static_cast<std::uint32_t>(b[at + 3]);
}

} // namespace p3fes::io
