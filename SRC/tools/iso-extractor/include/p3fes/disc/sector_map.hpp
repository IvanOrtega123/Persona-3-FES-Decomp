// Sector map of the disc image (docs/extraction-pipeline.md, "Sector map"): lets the runtime serve
// any sector of the original disc from the extracted package, without the image.
//
// Every sector is either covered by an extracted file (read from the file; bytes past the file's
// end in its last sector are zero) or, when that rule would not reproduce it exactly, stored
// verbatim in sectors/residue.bin. Sectors in neither are zero. The CVM headers and the ISO 9660
// structures of the outer volume and of each CVM are not files, so they end up in the residue.
#pragma once

#include "p3fes/disc/extractor.hpp"
#include "p3fes/io/byte_source.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace p3fes::disc {

inline constexpr std::uint32_t kSectorSize = 2048;
inline constexpr std::string_view kSectorMapMagic = "p3fes-sectors 1";

struct SectorMapStats {
    std::uint64_t imageSectors = 0;
    std::uint64_t coveredSectors = 0;
    std::uint64_t residueSectors = 0;
    std::uint64_t zeroSectors = 0; // neither covered nor stored
};

// Writes sectors/disc.map and sectors/residue.bin under outputDir from the files the extraction
// wrote (report.files with an output). Existing different files are not overwritten (throws).
SectorMapStats writeSectorMap(const io::ByteSource& image, const ExtractReport& report,
                              const std::filesystem::path& outputDir,
                              const std::function<void(const std::string&)>& log);

} // namespace p3fes::disc
