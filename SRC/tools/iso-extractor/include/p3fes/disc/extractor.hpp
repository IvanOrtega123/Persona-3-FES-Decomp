// Stage A/B/C entry point of the offline extraction pipeline
// (docs/extraction-pipeline.md): reads a PS2 disc image, unpacks the files of
// the ISO 9660 volume and of every CVM archive on it, copies the boot ELF to
// executable/main.elf, and writes provenance manifests.
//
// The input image is only ever opened for reading. Existing output files are
// never overwritten: an identical file is verified and kept, a different one
// stops the run.
#pragma once

#include "p3fes/disc/system_cnf.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace p3fes::disc {

inline constexpr std::string_view kExtractorVersion = "0.1.0";

enum class ExtractMode {
    Inspect,      // parse and list; read only directory structures
    ManifestOnly, // read and hash every file, write manifests, no asset files
    Full,         // write asset files and manifests
};

struct ExtractOptions {
    std::filesystem::path image;
    std::filesystem::path outputDir;      // ignored in Inspect mode
    ExtractMode mode = ExtractMode::Full;
    bool unpackCvm = true;                // unpack CVM contents into cvm/<NAME>/
    bool keepCvmContainers = false;       // also write the .CVM file itself under disc/
    bool hashImage = false;               // SHA-256 of the whole image (one extra full read)
    std::function<void(const std::string&)> log; // optional progress sink
};

struct ExtractedFile {
    std::string container;   // "iso" or the CVM's ISO path, e.g. "/DATA.CVM"
    std::string path;        // normalized path inside its container
    std::string rawName;     // identifier as stored on disc
    std::uint32_t lba = 0;   // relative to its container's ISO image
    std::uint64_t imageOffset = 0; // absolute byte offset inside the disc image
    std::uint32_t size = 0;
    std::string sha256;      // empty in Inspect mode
    std::string magicHex;    // first up to 16 bytes, hex; empty in Inspect mode
    std::string output;      // output path relative to outputDir ('/' separated), or ""
    bool written = false;    // written (or verified identical) in this run
};

struct ContainerInfo {
    std::string isoPath;     // e.g. "/DATA.CVM"
    std::uint64_t imageOffset = 0;
    std::uint64_t size = 0;
    std::string builder;
    bool hasZoneSector = false;
    std::string volumeId;
    std::uint32_t volumeBlocks = 0;
    std::uint32_t fileCount = 0;
    std::uint32_t directoryCount = 0;
};

struct ExtractReport {
    std::uint64_t imageSize = 0;
    std::string imageSha256;           // only with hashImage
    std::string systemId;
    std::string volumeId;
    std::string creationDate;
    std::uint32_t volumeBlocks = 0;
    std::vector<std::uint8_t> descriptorTypes;
    SystemCnf systemCnf;
    std::string serial;
    DiscRegion region = DiscRegion::Unknown;
    std::string knownTitle;            // empty when the release is not identified
    std::string bootElfSha256;
    std::uint32_t bootElfSize = 0;
    std::vector<ContainerInfo> containers;
    std::vector<ExtractedFile> files;  // every file, ISO first, then each CVM
    std::uint32_t isoDirectoryCount = 0;
    std::uint64_t bytesWritten = 0;
    std::uint32_t filesSkippedIdentical = 0;
};

// Throws io::FormatError / io::IoError / std::runtime_error on failure.
ExtractReport runExtraction(const ExtractOptions& options);

// Writes manifest/game.json, files.json, checksums.json, formats.json.
void writeManifests(const ExtractOptions& options, const ExtractReport& report);

} // namespace p3fes::disc
