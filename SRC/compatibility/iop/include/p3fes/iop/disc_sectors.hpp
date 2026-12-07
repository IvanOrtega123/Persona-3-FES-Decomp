// Sector-level view of the original disc, rebuilt from the extracted package's sector map
// (sectors/disc.map + sectors/residue.bin, written by p3fes-extract; docs/extraction-pipeline.md).
// Serves what CDVD sector reads return on hardware, without the disc image.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::iop {

class DiscSectors {
public:
    static constexpr std::uint32_t kSectorSize = 2048;

    // A file of the outer ISO 9660 volume, as its directory record gives it.
    struct Entry {
        std::uint32_t lba = 0;
        std::uint32_t size = 0;
        std::string rawName; // e.g. "DATA.CVM;1"
        std::string path;    // e.g. "/DATA.CVM"
    };

    // Reads <root>/sectors/disc.map. nullopt with `error` set when it is missing or malformed.
    static std::optional<DiscSectors> open(const std::filesystem::path& root, std::string& error);

    [[nodiscard]] std::uint64_t sectors() const noexcept { return sectors_; }
    // "\DATA.CVM;1", "/data.cvm" -> the entry (case-insensitive, version suffix ignored).
    [[nodiscard]] const Entry* find(std::string_view isoPath) const;
    // `out` must hold count * 2048 bytes. Error text on a range outside the disc or an I/O error.
    std::optional<std::string> read(std::uint64_t lba, std::uint32_t count, std::span<std::uint8_t> out) const;

private:
    struct FileExtent {
        std::uint32_t size = 0;
        std::string output; // relative to root
    };
    struct ResidueRun {
        std::uint64_t count = 0;
        std::uint64_t index = 0;
    };
    std::optional<std::string> readSector(std::uint64_t s, std::span<std::uint8_t> out) const;

    std::filesystem::path root_;
    std::uint64_t sectors_ = 0;
    std::vector<Entry> entries_;
    std::map<std::uint64_t, FileExtent> files_;
    std::map<std::uint64_t, ResidueRun> residue_;
    mutable std::shared_ptr<std::ifstream> residueFile_;
    mutable std::string openPath_;
    mutable std::shared_ptr<std::ifstream> openFile_;
};

// Normalises an ISO path for lookup: '\' -> '/', leading '/', upper case, ";n" removed.
std::string normaliseIsoPath(std::string_view path);

} // namespace p3fes::iop
