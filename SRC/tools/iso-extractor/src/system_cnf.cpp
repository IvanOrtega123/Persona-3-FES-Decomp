#include "p3fes/disc/system_cnf.hpp"

#include "p3fes/io/byte_source.hpp"

#include <array>
#include <cctype>

namespace p3fes::disc {

namespace {
std::string trim(std::string_view s)
{
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) {
        ++b;
    }
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) {
        --e;
    }
    return std::string(s.substr(b, e - b));
}

std::string upper(std::string s)
{
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}
} // namespace

SystemCnf parseSystemCnf(std::string_view text)
{
    if (text.size() > 64 * 1024) {
        throw io::FormatError("SYSTEM.CNF: unreasonably large");
    }
    SystemCnf cnf;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find_first_of("\r\n", pos);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string key = upper(trim(line.substr(0, eq)));
        if (!key.empty()) {
            cnf.values[key] = trim(line.substr(eq + 1));
        }
    }

    const auto boot = cnf.values.find("BOOT2");
    if (boot == cnf.values.end() || boot->second.empty()) {
        throw io::FormatError("SYSTEM.CNF: no BOOT2 entry");
    }
    cnf.bootPath = boot->second;
    constexpr std::string_view kDevice = "cdrom0:";
    if (upper(cnf.bootPath.substr(0, kDevice.size())) != upper(std::string(kDevice))) {
        throw io::FormatError("SYSTEM.CNF: BOOT2 is not a cdrom0: path");
    }
    std::string file = cnf.bootPath.substr(kDevice.size());
    while (!file.empty() && (file.front() == '\\' || file.front() == '/')) {
        file.erase(file.begin());
    }
    if (const auto semi = file.rfind(';'); semi != std::string::npos) {
        file.resize(semi);
    }
    if (file.empty() || file.find_first_of("\\/") != std::string::npos) {
        throw io::FormatError("SYSTEM.CNF: unsupported BOOT2 path '" + cnf.bootPath + "'");
    }
    cnf.bootFile = file;
    if (auto it = cnf.values.find("VER"); it != cnf.values.end()) {
        cnf.version = it->second;
    }
    if (auto it = cnf.values.find("VMODE"); it != cnf.values.end()) {
        cnf.videoMode = it->second;
    }
    return cnf;
}

DiscRegion regionFromSerial(std::string_view bootFile)
{
    const std::string prefix = upper(std::string(bootFile.substr(0, 4)));
    if (prefix == "SLUS" || prefix == "SCUS") {
        return DiscRegion::NtscU;
    }
    if (prefix == "SLES" || prefix == "SCES") {
        return DiscRegion::Pal;
    }
    if (prefix == "SLPM" || prefix == "SLPS" || prefix == "SCPS") {
        return DiscRegion::NtscJ;
    }
    if (prefix == "SLKA" || prefix == "SCKA") {
        return DiscRegion::NtscK;
    }
    return DiscRegion::Unknown;
}

std::string_view regionName(DiscRegion region)
{
    switch (region) {
    case DiscRegion::NtscU: return "NTSC-U";
    case DiscRegion::Pal: return "PAL";
    case DiscRegion::NtscJ: return "NTSC-J";
    case DiscRegion::NtscK: return "NTSC-K";
    case DiscRegion::Unknown: break;
    }
    return "unknown";
}

std::string serialFromBootFile(std::string_view bootFile)
{
    std::string s;
    for (const char c : bootFile) {
        if (c == '_') {
            s.push_back('-');
        } else if (c != '.') {
            s.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    return s;
}

std::optional<KnownRelease> lookupRelease(std::string_view serial)
{
    static constexpr std::array<KnownRelease, 2> kKnown = {{
        {"SLES-55354", "Persona 3 FES (Europe)",
         "observed: SYSTEM.CNF of the project's reference Europe disc"},
        {"SLUS-21621", "Persona 3 FES (USA)",
         "community research (P3FES-Decompilation, fes-pc-recomp); not yet verified locally"},
    }};
    for (const auto& r : kKnown) {
        if (r.serial == serial) {
            return r;
        }
    }
    return std::nullopt;
}

} // namespace p3fes::disc
