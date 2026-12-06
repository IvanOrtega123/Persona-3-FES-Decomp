// CRI ROFS "CVM" archive reader.
//
// Observed on the P3FES Europe disc (docs/asset-formats.md, "CVM"):
//   0x00  "CVMH" magic
//   0x04  u64 big-endian: header length after offset 0x0C (0x7F4, so header = 0x800)
//   0x1C  u64 big-endian: total archive size in bytes (matches the ISO 9660 file size)
//   0x24  7-byte ISO 9660 style recording date
//   0x34  builder string, e.g. "ROFSROFSBLD Ver.1.52 2003-06-09"
//   0x800 "ZONE" sector (meaning not yet understood)
//   0x1800 start of an ordinary, unscrambled ISO 9660 image
// Other fields are unknown and are preserved, not interpreted. Archives whose
// embedded image is not a plain ISO 9660 (for example a scrambled directory)
// are rejected rather than guessed at.
#pragma once

#include "p3fes/disc/iso9660.hpp"

#include <memory>

namespace p3fes::disc {

inline constexpr std::uint64_t kCvmIsoOffset = 0x1800;

struct CvmHeader {
    std::uint64_t headerLength = 0; // field at 0x04
    std::uint64_t declaredSize = 0; // field at 0x1C
    std::string builder;            // NUL-terminated text at 0x34
    bool hasZoneSector = false;     // "ZONE" at 0x800
};

class CvmArchive {
public:
    // source covers exactly the CVM file. It must outlive the archive.
    static CvmArchive open(const io::ByteSource& source, const IsoLimits& limits = {});

    [[nodiscard]] const CvmHeader& header() const { return header_; }
    [[nodiscard]] const Iso9660Image& image() const { return *image_; }
    // Offset of the embedded ISO 9660 image inside the CVM file.
    [[nodiscard]] std::uint64_t isoOffset() const { return kCvmIsoOffset; }

    static bool looksLikeCvm(const io::ByteSource& source);

private:
    CvmHeader header_;
    std::unique_ptr<io::SubSource> isoWindow_;
    std::unique_ptr<Iso9660Image> image_;
};

} // namespace p3fes::disc
