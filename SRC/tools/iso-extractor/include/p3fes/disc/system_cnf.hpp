// PS2 SYSTEM.CNF parsing and disc identification.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace p3fes::disc {

struct SystemCnf {
    std::map<std::string, std::string> values; // raw KEY=VALUE pairs, keys upper-case
    std::string bootPath;   // BOOT2 value, e.g. "cdrom0:\SLES_553.54;1"
    std::string bootFile;   // file part without device or version, e.g. "SLES_553.54"
    std::string version;    // VER
    std::string videoMode;  // VMODE (NTSC / PAL), may be empty
};

// Throws io::FormatError when BOOT2 is missing or not a cdrom0: path.
[[nodiscard]] SystemCnf parseSystemCnf(std::string_view text);

// Region implied by a serial prefix. Only the prefix is interpreted; this does
// not claim anything about the content of a specific release.
enum class DiscRegion { Unknown, NtscU, Pal, NtscJ, NtscK };

[[nodiscard]] DiscRegion regionFromSerial(std::string_view bootFile);
[[nodiscard]] std::string_view regionName(DiscRegion region);

// "SLES_553.54" -> "SLES-55354"
[[nodiscard]] std::string serialFromBootFile(std::string_view bootFile);

// Releases this project has actually identified. Returns nullopt otherwise.
struct KnownRelease {
    std::string_view serial;
    std::string_view title;
    std::string_view source; // where the identification comes from
};
[[nodiscard]] std::optional<KnownRelease> lookupRelease(std::string_view serial);

} // namespace p3fes::disc
