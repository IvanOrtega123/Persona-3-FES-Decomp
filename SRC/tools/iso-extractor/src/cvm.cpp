#include "p3fes/disc/cvm.hpp"

#include <algorithm>
#include <cstring>

namespace p3fes::disc {

using io::FormatError;

namespace {
std::uint64_t loadBe64(std::span<const std::uint8_t> b, std::size_t at)
{
    return (static_cast<std::uint64_t>(io::loadBe32(b, at)) << 32) | io::loadBe32(b, at + 4);
}
} // namespace

bool CvmArchive::looksLikeCvm(const io::ByteSource& source)
{
    if (source.size() < 4) {
        return false;
    }
    std::uint8_t magic[4];
    source.read(0, magic);
    return std::memcmp(magic, "CVMH", 4) == 0;
}

CvmArchive CvmArchive::open(const io::ByteSource& source, const IsoLimits& limits)
{
    if (source.size() < kCvmIsoOffset) {
        throw FormatError("CVM: file smaller than its header");
    }
    const auto head = source.readVector(0, static_cast<std::size_t>(kCvmIsoOffset));
    const std::span<const std::uint8_t> h(head);
    if (std::memcmp(h.data(), "CVMH", 4) != 0) {
        throw FormatError("CVM: missing CVMH magic");
    }

    CvmArchive archive;
    archive.header_.headerLength = loadBe64(h, 0x04);
    archive.header_.declaredSize = loadBe64(h, 0x1C);
    if (archive.header_.headerLength + 0x0C != 0x800) {
        throw FormatError("CVM: unexpected header length " +
                          std::to_string(archive.header_.headerLength));
    }
    if (archive.header_.declaredSize != source.size()) {
        throw FormatError("CVM: declared size " + std::to_string(archive.header_.declaredSize) +
                          " does not match file size " + std::to_string(source.size()));
    }
    const auto builderBytes = h.subspan(0x34, 0x40);
    const auto nul = std::find(builderBytes.begin(), builderBytes.end(), std::uint8_t{0});
    archive.header_.builder.assign(builderBytes.begin(), nul);
    archive.header_.hasZoneSector = std::memcmp(h.data() + 0x800, "ZONE", 4) == 0;

    archive.isoWindow_ =
        std::make_unique<io::SubSource>(source, kCvmIsoOffset, source.size() - kCvmIsoOffset);
    try {
        archive.image_ =
            std::make_unique<Iso9660Image>(Iso9660Image::open(*archive.isoWindow_, limits));
    } catch (const FormatError& e) {
        throw FormatError(std::string("CVM: embedded image is not a plain ISO 9660 image (") +
                          e.what() + ")");
    }
    return archive;
}

} // namespace p3fes::disc
