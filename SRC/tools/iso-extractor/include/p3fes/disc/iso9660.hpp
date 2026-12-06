// Read-only ISO 9660 parser for PS2 disc images and for the ISO 9660 images
// embedded in CRI CVM archives.
//
// Scope (see docs/asset-formats.md, "ISO 9660"):
//   * Primary Volume Descriptor only (no Joliet, Rock Ridge or UDF).
//   * Logical block size 2048.
//   * Single-extent, non-interleaved files without extended attribute records.
// Anything outside that scope is rejected with FormatError rather than guessed.
#pragma once

#include "p3fes/io/byte_source.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::disc {

inline constexpr std::uint32_t kIsoBlockSize = 2048;

struct IsoVolumeInfo {
    std::string systemId;        // PVD 8..39, trailing spaces removed
    std::string volumeId;        // PVD 40..71
    std::uint32_t volumeBlocks = 0;
    std::uint16_t blockSize = 0;
    std::string creationDate;    // PVD 813..829 as text (digits), may be empty
    std::uint32_t rootLba = 0;
    std::uint32_t rootSize = 0;
    std::vector<std::uint8_t> descriptorTypes; // types seen at sectors 16.. until terminator
};

struct IsoEntry {
    std::string rawName;     // identifier exactly as stored, e.g. "SLES_553.54;1"
    std::string path;        // normalized, '/'-separated, starts with '/', no ";1"
    bool isDirectory = false;
    std::uint32_t lba = 0;   // first logical block, relative to the image start
    std::uint32_t size = 0;  // data length in bytes
    std::uint8_t flags = 0;  // raw file flags byte
    std::array<std::uint8_t, 7> recordingTime{};
    std::uint32_t depth = 0; // 0 for entries in the root directory
};

struct IsoLimits {
    std::uint32_t maxDepth = 32;
    std::uint32_t maxEntries = 1'000'000;
    std::uint32_t maxDirectoryBytes = 16u * 1024u * 1024u;
    std::uint32_t maxDescriptors = 64;
};

class Iso9660Image {
public:
    // Parses descriptors and the whole directory tree. The source must outlive
    // the returned object. Throws io::FormatError / io::IoError.
    static Iso9660Image open(const io::ByteSource& source, const IsoLimits& limits = {});

    [[nodiscard]] const IsoVolumeInfo& volume() const { return volume_; }
    // Pre-order: each directory precedes its children; siblings keep disc order.
    [[nodiscard]] const std::vector<IsoEntry>& entries() const { return entries_; }
    [[nodiscard]] const io::ByteSource& source() const { return *source_; }

    // ASCII case-insensitive lookup of a normalized path such as "/SYSTEM.CNF".
    [[nodiscard]] const IsoEntry* find(std::string_view path) const;

    [[nodiscard]] std::uint64_t dataOffset(const IsoEntry& entry) const
    {
        return static_cast<std::uint64_t>(entry.lba) * kIsoBlockSize;
    }

    // Reads from a file's data; throws if [offset, offset+dst.size()) exceeds it.
    void readFile(const IsoEntry& entry, std::uint64_t offset, std::span<std::uint8_t> dst) const;
    [[nodiscard]] std::vector<std::uint8_t> readWholeFile(const IsoEntry& entry,
                                                          std::uint32_t maxBytes) const;

private:
    const io::ByteSource* source_ = nullptr;
    IsoVolumeInfo volume_;
    std::vector<IsoEntry> entries_;
};

// Turns a stored identifier into a safe path component:
//   "SLES_553.54;1" -> "SLES_553.54", "ENTRIES.;1" -> "ENTRIES".
// Returns nullopt when the result would be unsafe on Windows or POSIX
// (empty, ".", "..", separators, control or reserved characters, reserved
// device names such as CON or NUL, trailing space).
[[nodiscard]] std::optional<std::string> normalizeIdentifier(std::string_view raw);

} // namespace p3fes::disc
