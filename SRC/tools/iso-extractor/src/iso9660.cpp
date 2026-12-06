#include "p3fes/disc/iso9660.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <unordered_set>

namespace p3fes::disc {

using io::FormatError;

namespace {

std::string trimRight(std::string_view s)
{
    std::size_t end = s.size();
    while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\0')) {
        --end;
    }
    return std::string(s.substr(0, end));
}

std::string asText(std::span<const std::uint8_t> bytes)
{
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// Both-endian 32-bit field (ECMA-119 7.3.3): the two copies must agree.
std::uint32_t loadBoth32(std::span<const std::uint8_t> b, std::size_t at, const char* what)
{
    const std::uint32_t le = io::loadLe32(b, at);
    const std::uint32_t be = io::loadBe32(b, at + 4);
    if (le != be) {
        throw FormatError(std::string("ISO 9660: both-endian mismatch in ") + what);
    }
    return le;
}

std::uint16_t loadBoth16(std::span<const std::uint8_t> b, std::size_t at, const char* what)
{
    const std::uint16_t le = io::loadLe16(b, at);
    const std::uint16_t be = io::loadBe16(b, at + 2);
    if (le != be) {
        throw FormatError(std::string("ISO 9660: both-endian mismatch in ") + what);
    }
    return le;
}

bool iequals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::toupper(static_cast<unsigned char>(a[i])) !=
            std::toupper(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string upper(std::string_view s)
{
    std::string r(s);
    for (char& c : r) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return r;
}

bool isReservedDeviceName(std::string_view name)
{
    // Windows treats these as devices regardless of extension.
    const std::string stem = upper(name.substr(0, name.find('.')));
    static const std::set<std::string> kReserved = {
        "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
        "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    return kReserved.contains(stem);
}

} // namespace

std::optional<std::string> normalizeIdentifier(std::string_view raw)
{
    std::string_view name = raw;
    if (const auto semi = name.rfind(';'); semi != std::string_view::npos) {
        const std::string_view version = name.substr(semi + 1);
        if (version.empty() || !std::all_of(version.begin(), version.end(), [](char c) {
                return c >= '0' && c <= '9';
            })) {
            return std::nullopt;
        }
        name = name.substr(0, semi);
    }
    // ECMA-119 writes "NAME." for a file without an extension.
    if (!name.empty() && name.back() == '.') {
        name.remove_suffix(1);
    }
    if (name.empty() || name == "." || name == "..") {
        return std::nullopt;
    }
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c >= 0x7F) {
            return std::nullopt;
        }
        switch (c) {
        case '/': case '\\': case ':': case '*': case '?': case '"': case '<': case '>':
        case '|': case ';':
            return std::nullopt;
        default:
            break;
        }
    }
    if (name.back() == ' ' || name.back() == '.' || isReservedDeviceName(name)) {
        return std::nullopt;
    }
    return std::string(name);
}

Iso9660Image Iso9660Image::open(const io::ByteSource& source, const IsoLimits& limits)
{
    Iso9660Image image;
    image.source_ = &source;

    // --- Volume descriptor set (starts at logical sector 16) ---
    std::optional<std::vector<std::uint8_t>> pvd;
    bool terminated = false;
    for (std::uint32_t i = 0; i < limits.maxDescriptors; ++i) {
        const std::uint64_t offset = (16ull + i) * kIsoBlockSize;
        if (!io::rangeFits(offset, kIsoBlockSize, source.size())) {
            throw FormatError("ISO 9660: image ends inside the volume descriptor set");
        }
        auto desc = source.readVector(offset, kIsoBlockSize);
        if (std::string_view(reinterpret_cast<const char*>(desc.data() + 1), 5) != "CD001") {
            throw FormatError("ISO 9660: missing CD001 standard identifier at sector " +
                              std::to_string(16 + i));
        }
        image.volume_.descriptorTypes.push_back(desc[0]);
        if (desc[0] == 1 && !pvd) {
            pvd = std::move(desc);
        } else if (desc[0] == 255) {
            terminated = true;
            break;
        }
    }
    if (!pvd) {
        throw FormatError("ISO 9660: no primary volume descriptor");
    }
    if (!terminated) {
        throw FormatError("ISO 9660: volume descriptor set terminator not found");
    }

    const std::span<const std::uint8_t> p(*pvd);
    IsoVolumeInfo& vol = image.volume_;
    vol.systemId = trimRight(asText(p.subspan(8, 32)));
    vol.volumeId = trimRight(asText(p.subspan(40, 32)));
    vol.volumeBlocks = loadBoth32(p, 80, "volume space size");
    vol.blockSize = loadBoth16(p, 128, "logical block size");
    vol.creationDate = trimRight(asText(p.subspan(813, 16)));
    if (vol.blockSize != kIsoBlockSize) {
        throw FormatError("ISO 9660: unsupported logical block size " +
                          std::to_string(vol.blockSize));
    }
    const std::uint64_t volumeBytes = static_cast<std::uint64_t>(vol.volumeBlocks) * kIsoBlockSize;
    if (volumeBytes > source.size()) {
        throw FormatError("ISO 9660: image is truncated (volume declares " +
                          std::to_string(volumeBytes) + " bytes, source has " +
                          std::to_string(source.size()) + ")");
    }

    const std::span<const std::uint8_t> rootRecord = p.subspan(156, 34);
    if (rootRecord[0] != 34) {
        throw FormatError("ISO 9660: malformed root directory record");
    }
    vol.rootLba = loadBoth32(rootRecord, 2, "root extent");
    vol.rootSize = loadBoth32(rootRecord, 10, "root size");

    auto checkExtent = [&](std::uint32_t lba, std::uint32_t size, const std::string& what) {
        if (!io::rangeFits(static_cast<std::uint64_t>(lba) * kIsoBlockSize, size, volumeBytes)) {
            throw FormatError("ISO 9660: extent of " + what + " lies outside the volume");
        }
    };
    checkExtent(vol.rootLba, vol.rootSize, "root directory");

    // --- Directory tree (depth-first, pre-order, disc order within a directory) ---
    std::unordered_set<std::uint32_t> visitedDirs{vol.rootLba};

    auto walk = [&](auto& self, std::uint32_t lba, std::uint32_t size, const std::string& path,
                    std::uint32_t depth) -> void {
        const std::string shown = path.empty() ? "/" : path;
        if (size > limits.maxDirectoryBytes) {
            throw FormatError("ISO 9660: directory too large: " + shown);
        }
        const auto data = source.readVector(static_cast<std::uint64_t>(lba) * kIsoBlockSize, size);
        const std::span<const std::uint8_t> d(data);

        std::set<std::string> seenNames;
        std::size_t pos = 0;
        while (pos < d.size()) {
            const std::uint8_t len = d[pos];
            if (len == 0) {
                // Records never span sectors; zero padding moves to the next one.
                pos = (pos / kIsoBlockSize + 1) * kIsoBlockSize;
                continue;
            }
            const std::size_t sectorEnd = (pos / kIsoBlockSize + 1) * kIsoBlockSize;
            if (len < 34 || pos + len > d.size() || pos + len > sectorEnd) {
                throw FormatError("ISO 9660: malformed directory record in " + shown);
            }
            const auto rec = d.subspan(pos, len);
            pos += len;

            const std::uint8_t nameLen = rec[32];
            if (33u + nameLen > len) {
                throw FormatError("ISO 9660: identifier overruns its directory record in " + shown);
            }
            if (nameLen == 1 && (rec[33] == 0 || rec[33] == 1)) {
                continue; // "." and ".."
            }
            if (rec[1] != 0) {
                throw FormatError("ISO 9660: extended attribute records are not supported");
            }
            const std::uint8_t flags = rec[25];
            if (flags & 0x80) {
                throw FormatError("ISO 9660: multi-extent files are not supported");
            }
            if (rec[26] != 0 || rec[27] != 0) {
                throw FormatError("ISO 9660: interleaved files are not supported");
            }

            IsoEntry e;
            e.rawName = asText(rec.subspan(33, nameLen));
            e.isDirectory = (flags & 0x02) != 0;
            e.lba = loadBoth32(rec, 2, "extent location");
            e.size = loadBoth32(rec, 10, "data length");
            e.flags = flags;
            std::copy_n(rec.begin() + 18, 7, e.recordingTime.begin());
            e.depth = depth;

            const auto component = normalizeIdentifier(e.rawName);
            if (!component) {
                throw FormatError("ISO 9660: unsafe or invalid identifier '" + e.rawName +
                                  "' in " + shown);
            }
            if (!seenNames.insert(upper(*component)).second) {
                throw FormatError("ISO 9660: duplicate name '" + *component + "' in " + shown);
            }
            e.path = path + "/" + *component;
            checkExtent(e.lba, e.size, e.path);

            if (image.entries_.size() >= limits.maxEntries) {
                throw FormatError("ISO 9660: entry count limit exceeded");
            }
            const IsoEntry copy = e;
            image.entries_.push_back(std::move(e));

            if (copy.isDirectory) {
                if (depth + 1 > limits.maxDepth) {
                    throw FormatError("ISO 9660: directory nesting too deep at " + copy.path);
                }
                if (!visitedDirs.insert(copy.lba).second) {
                    throw FormatError("ISO 9660: directory loop or shared extent at " + copy.path);
                }
                self(self, copy.lba, copy.size, copy.path, depth + 1);
            }
        }
    };
    walk(walk, vol.rootLba, vol.rootSize, std::string(), 0);
    return image;
}

const IsoEntry* Iso9660Image::find(std::string_view path) const
{
    for (const auto& e : entries_) {
        if (iequals(e.path, path)) {
            return &e;
        }
    }
    return nullptr;
}

void Iso9660Image::readFile(const IsoEntry& entry, std::uint64_t offset,
                            std::span<std::uint8_t> dst) const
{
    if (entry.isDirectory) {
        throw io::IoError("cannot read a directory as a file: " + entry.path);
    }
    if (!io::rangeFits(offset, dst.size(), entry.size)) {
        throw io::IoError("read past end of file: " + entry.path);
    }
    source_->read(dataOffset(entry) + offset, dst);
}

std::vector<std::uint8_t> Iso9660Image::readWholeFile(const IsoEntry& entry,
                                                      std::uint32_t maxBytes) const
{
    if (entry.size > maxBytes) {
        throw io::IoError("file larger than the allowed maximum: " + entry.path);
    }
    std::vector<std::uint8_t> out(entry.size);
    readFile(entry, 0, out);
    return out;
}

} // namespace p3fes::disc
