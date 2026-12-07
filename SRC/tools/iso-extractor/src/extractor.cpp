#include "p3fes/disc/extractor.hpp"

#include "p3fes/crypto/sha256.hpp"
#include "p3fes/disc/cvm.hpp"
#include "p3fes/disc/iso9660.hpp"
#include "p3fes/disc/sector_map.hpp"
#include "p3fes/io/byte_source.hpp"
#include "p3fes/json/json_writer.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace p3fes::disc {

namespace fs = std::filesystem;
using crypto::Sha256;

namespace {

constexpr std::size_t kChunk = 1u << 20;
constexpr std::uint32_t kMaxSystemCnf = 64 * 1024;

std::string toHex(std::span<const std::uint8_t> bytes)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s;
    s.reserve(bytes.size() * 2);
    for (const auto b : bytes) {
        s.push_back(kHex[b >> 4]);
        s.push_back(kHex[b & 0x0F]);
    }
    return s;
}

std::string upperAscii(std::string s)
{
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string extensionOf(std::string_view path)
{
    const auto slash = path.rfind('/');
    const std::string_view leaf = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const auto dot = leaf.rfind('.');
    return dot == std::string_view::npos ? std::string() : upperAscii(std::string(leaf.substr(dot + 1)));
}

std::string stemOf(std::string_view path)
{
    const auto slash = path.rfind('/');
    std::string_view leaf = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const auto dot = leaf.rfind('.');
    if (dot != std::string_view::npos) {
        leaf = leaf.substr(0, dot);
    }
    return std::string(leaf);
}

// Joins a '/'-separated relative path (already validated component by component)
// onto a base directory.
fs::path joinRelative(const fs::path& base, std::string_view rel)
{
    fs::path p = base;
    std::size_t pos = 0;
    while (pos < rel.size()) {
        auto next = rel.find('/', pos);
        if (next == std::string_view::npos) {
            next = rel.size();
        }
        if (next > pos) {
            p /= fs::path(std::string(rel.substr(pos, next - pos)));
        }
        pos = next + 1;
    }
    return p;
}

struct HashResult {
    std::string sha256;
    std::string magicHex;
};

HashResult hashRange(const io::ByteSource& src, std::uint64_t offset, std::uint64_t size,
                     std::ostream* sink)
{
    Sha256 h;
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, size)));
    HashResult r;
    std::uint64_t done = 0;
    while (done < size) {
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, size - done));
        const std::span<std::uint8_t> chunk(buf.data(), n);
        src.read(offset + done, chunk);
        if (done == 0) {
            r.magicHex = toHex(chunk.first(std::min<std::size_t>(16, n)));
        }
        h.update(chunk);
        if (sink != nullptr) {
            sink->write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(n));
            if (!*sink) {
                throw io::IoError("write failed");
            }
        }
        done += n;
    }
    r.sha256 = Sha256::toHex(h.finish());
    return r;
}

std::string hashExistingFile(const fs::path& p)
{
    io::FileSource existing(p);
    return hashRange(existing, 0, existing.size(), nullptr).sha256;
}

class Writer {
public:
    Writer(const ExtractOptions& o, ExtractReport& r) : opts_(o), report_(r) {}

    // Hashes [offset, offset+size) of src and, in Full mode, stores it at rel.
    HashResult emit(const io::ByteSource& src, std::uint64_t offset, std::uint64_t size,
                    const std::string& rel)
    {
        if (opts_.mode != ExtractMode::Full) {
            return hashRange(src, offset, size, nullptr);
        }
        const fs::path dest = joinRelative(opts_.outputDir, rel);
        std::error_code ec;
        if (fs::exists(dest, ec)) {
            if (fs::is_directory(dest) || fs::file_size(dest) != size) {
                throw std::runtime_error("refusing to overwrite a different existing file: " +
                                         dest.string());
            }
            HashResult r = hashRange(src, offset, size, nullptr);
            if (hashExistingFile(dest) != r.sha256) {
                throw std::runtime_error("refusing to overwrite a different existing file: " +
                                         dest.string());
            }
            ++report_.filesSkippedIdentical;
            return r;
        }
        fs::create_directories(dest.parent_path());
        fs::path temp = dest;
        temp += ".partial";
        HashResult r;
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) {
                throw io::IoError("cannot create " + temp.string());
            }
            r = hashRange(src, offset, size, &out);
            out.close();
            if (!out) {
                throw io::IoError("cannot finish writing " + temp.string());
            }
        }
        fs::rename(temp, dest);
        report_.bytesWritten += size;
        return r;
    }

private:
    const ExtractOptions& opts_;
    ExtractReport& report_;
};

void log(const ExtractOptions& o, const std::string& msg)
{
    if (o.log) {
        o.log(msg);
    }
}

} // namespace

ExtractReport runExtraction(const ExtractOptions& opts)
{
    ExtractReport report;
    const io::FileSource image(opts.image);
    report.imageSize = image.size();

    const Iso9660Image iso = Iso9660Image::open(image);
    report.systemId = iso.volume().systemId;
    report.volumeId = iso.volume().volumeId;
    report.creationDate = iso.volume().creationDate;
    report.volumeBlocks = iso.volume().volumeBlocks;
    report.descriptorTypes = iso.volume().descriptorTypes;

    const IsoEntry* cnfEntry = iso.find("/SYSTEM.CNF");
    if (cnfEntry == nullptr || cnfEntry->isDirectory) {
        throw io::FormatError("disc has no SYSTEM.CNF; not a PS2 game disc?");
    }
    const auto cnfBytes = iso.readWholeFile(*cnfEntry, kMaxSystemCnf);
    report.systemCnf = parseSystemCnf(
        std::string_view(reinterpret_cast<const char*>(cnfBytes.data()), cnfBytes.size()));
    report.serial = serialFromBootFile(report.systemCnf.bootFile);
    report.region = regionFromSerial(report.systemCnf.bootFile);
    if (const auto known = lookupRelease(report.serial)) {
        report.knownTitle = std::string(known->title);
    }
    const IsoEntry* bootEntry = iso.find("/" + report.systemCnf.bootFile);
    if (bootEntry == nullptr || bootEntry->isDirectory) {
        throw io::FormatError("boot executable named by SYSTEM.CNF is missing: " +
                              report.systemCnf.bootFile);
    }
    report.bootElfSize = bootEntry->size;
    log(opts, "disc " + report.serial + " (" + std::string(regionName(report.region)) + "), boot " +
                  report.systemCnf.bootFile);

    const bool readData = opts.mode != ExtractMode::Inspect;
    if (opts.mode == ExtractMode::Full) {
        fs::create_directories(opts.outputDir);
    }
    if (readData && opts.hashImage) {
        log(opts, "hashing the whole image");
        report.imageSha256 = hashRange(image, 0, image.size(), nullptr).sha256;
    }

    Writer writer(opts, report);
    std::vector<const IsoEntry*> cvms;

    // --- Files of the outer ISO 9660 volume ---
    for (const IsoEntry& e : iso.entries()) {
        if (e.isDirectory) {
            ++report.isoDirectoryCount;
            continue;
        }
        bool isCvm = false;
        if (extensionOf(e.path) == "CVM") {
            const io::SubSource window(image, iso.dataOffset(e), e.size);
            isCvm = CvmArchive::looksLikeCvm(window);
        }
        if (isCvm) {
            cvms.push_back(&e);
        }

        ExtractedFile f;
        f.container = "iso";
        f.path = e.path;
        f.rawName = e.rawName;
        f.lba = e.lba;
        f.imageOffset = iso.dataOffset(e);
        f.size = e.size;
        const bool storeFile = !isCvm || opts.keepCvmContainers;
        const bool hashFile = readData && (!isCvm || opts.keepCvmContainers || opts.hashImage);
        if (hashFile) {
            if (storeFile) {
                const auto r = writer.emit(image, f.imageOffset, f.size, "disc" + e.path);
                f.sha256 = r.sha256;
                f.magicHex = r.magicHex;
                f.output = opts.mode == ExtractMode::Full ? "disc" + e.path : "";
                f.written = opts.mode == ExtractMode::Full;
            } else {
                const auto r = hashRange(image, f.imageOffset, f.size, nullptr);
                f.sha256 = r.sha256;
                f.magicHex = r.magicHex;
            }
        }
        if (&e == bootEntry && readData) {
            const auto r = writer.emit(image, f.imageOffset, f.size, "executable/main.elf");
            report.bootElfSha256 = r.sha256;
        }
        report.files.push_back(std::move(f));
    }

    // --- Files inside each CVM archive ---
    if (opts.unpackCvm) {
        for (const IsoEntry* c : cvms) {
            const std::uint64_t cvmOffset = iso.dataOffset(*c);
            const io::SubSource window(image, cvmOffset, c->size);
            const CvmArchive cvm = CvmArchive::open(window);

            ContainerInfo info;
            info.isoPath = c->path;
            info.imageOffset = cvmOffset;
            info.size = c->size;
            info.builder = cvm.header().builder;
            info.hasZoneSector = cvm.header().hasZoneSector;
            info.volumeId = cvm.image().volume().volumeId;
            info.volumeBlocks = cvm.image().volume().volumeBlocks;

            const std::string prefix = "cvm/" + stemOf(c->path);
            std::size_t done = 0;
            for (const IsoEntry& e : cvm.image().entries()) {
                if (e.isDirectory) {
                    ++info.directoryCount;
                    continue;
                }
                ++info.fileCount;
                ExtractedFile f;
                f.container = c->path;
                f.path = e.path;
                f.rawName = e.rawName;
                f.lba = e.lba;
                f.imageOffset = cvmOffset + cvm.isoOffset() + cvm.image().dataOffset(e);
                f.size = e.size;
                if (readData) {
                    const auto r = writer.emit(image, f.imageOffset, f.size, prefix + e.path);
                    f.sha256 = r.sha256;
                    f.magicHex = r.magicHex;
                    if (opts.mode == ExtractMode::Full) {
                        f.output = prefix + e.path;
                        f.written = true;
                    }
                    if (++done % 500 == 0) {
                        log(opts, "  " + c->path + ": " + std::to_string(done) + " files");
                    }
                }
                report.files.push_back(std::move(f));
            }
            log(opts, c->path + ": " + std::to_string(info.fileCount) + " files, " +
                          std::to_string(info.directoryCount) + " directories");
            report.containers.push_back(std::move(info));
        }
    }
    // --- Sector map: every non-file sector the runtime may read (CVM headers, ISO structures) ---
    if (opts.mode == ExtractMode::Full && opts.unpackCvm) {
        writeSectorMap(image, report, opts.outputDir, [&](const std::string& l) { log(opts, l); });
    }
    return report;
}

namespace {

void writeJsonFile(const fs::path& path, const std::function<void(json::JsonWriter&)>& body)
{
    fs::create_directories(path.parent_path());
    fs::path temp = path;
    temp += ".partial";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw io::IoError("cannot create " + temp.string());
        }
        json::JsonWriter w(out);
        body(w);
        w.finish();
        out.close();
        if (!out) {
            throw io::IoError("cannot write " + temp.string());
        }
    }
    // Manifests are tool output, not extracted resources: replacing them is allowed.
    fs::rename(temp, path);
}

std::string magicAscii(std::string_view hex4)
{
    std::string s;
    for (std::size_t i = 0; i + 1 < hex4.size(); i += 2) {
        const int v = std::stoi(std::string(hex4.substr(i, 2)), nullptr, 16);
        s.push_back(v >= 0x20 && v < 0x7F ? static_cast<char>(v) : '.');
    }
    return s;
}

} // namespace

void writeManifests(const ExtractOptions& opts, const ExtractReport& report)
{
    const fs::path dir = opts.outputDir / "manifest";

    writeJsonFile(dir / "game.json", [&](json::JsonWriter& w) {
        w.beginObject();
        w.key("schema").value("p3fes.game/1");
        w.key("extractor_version").value(kExtractorVersion);
        w.key("serial").value(report.serial);
        w.key("region").value(regionName(report.region));
        w.key("known_title");
        if (report.knownTitle.empty()) {
            w.null();
        } else {
            w.value(report.knownTitle);
        }
        w.key("boot_file").value(report.systemCnf.bootFile);
        w.key("boot_elf_size").value(report.bootElfSize);
        w.key("boot_elf_sha256").value(report.bootElfSha256);
        w.key("system_cnf").beginObject();
        for (const auto& [k, v] : report.systemCnf.values) {
            w.key(k).value(v);
        }
        w.endObject();
        w.key("image").beginObject();
        w.key("file_name").value(opts.image.filename().string());
        w.key("size").value(report.imageSize);
        w.key("sha256");
        if (report.imageSha256.empty()) {
            w.null();
        } else {
            w.value(report.imageSha256);
        }
        w.key("system_id").value(report.systemId);
        w.key("volume_id").value(report.volumeId);
        w.key("creation_date").value(report.creationDate);
        w.key("volume_blocks").value(report.volumeBlocks);
        w.key("descriptor_types").beginArray();
        for (const auto t : report.descriptorTypes) {
            w.value(static_cast<std::uint32_t>(t));
        }
        w.endArray();
        w.key("directory_count").value(report.isoDirectoryCount);
        w.endObject();
        w.key("containers").beginArray();
        for (const auto& c : report.containers) {
            w.beginObject();
            w.key("format").value("cri-cvm");
            w.key("iso_path").value(c.isoPath);
            w.key("image_offset").value(c.imageOffset);
            w.key("size").value(c.size);
            w.key("builder").value(c.builder);
            w.key("zone_sector").value(c.hasZoneSector);
            w.key("embedded_iso_offset").value(static_cast<std::uint64_t>(kCvmIsoOffset));
            w.key("volume_id").value(c.volumeId);
            w.key("volume_blocks").value(c.volumeBlocks);
            w.key("file_count").value(c.fileCount);
            w.key("directory_count").value(c.directoryCount);
            w.endObject();
        }
        w.endArray();
        w.key("file_count").value(static_cast<std::uint64_t>(report.files.size()));
        w.endObject();
    });

    writeJsonFile(dir / "files.json", [&](json::JsonWriter& w) {
        w.beginObject();
        w.key("schema").value("p3fes.files/1");
        w.key("files").beginArray();
        for (const auto& f : report.files) {
            w.beginObject();
            w.key("container").value(f.container);
            w.key("path").value(f.path);
            w.key("raw_name").value(f.rawName);
            w.key("lba").value(f.lba);
            w.key("image_offset").value(f.imageOffset);
            w.key("size").value(f.size);
            w.key("sha256");
            if (f.sha256.empty()) {
                w.null();
            } else {
                w.value(f.sha256);
            }
            w.key("head");
            if (f.magicHex.empty()) {
                w.null();
            } else {
                w.value(f.magicHex);
            }
            w.key("output");
            if (f.output.empty()) {
                w.null();
            } else {
                w.value(f.output);
            }
            w.endObject();
        }
        w.endArray();
        w.endObject();
    });

    writeJsonFile(dir / "checksums.json", [&](json::JsonWriter& w) {
        w.beginObject();
        w.key("schema").value("p3fes.checksums/1");
        w.key("algorithm").value("sha256");
        w.key("image");
        if (report.imageSha256.empty()) {
            w.null();
        } else {
            w.value(report.imageSha256);
        }
        w.key("files").beginObject();
        for (const auto& f : report.files) {
            if (!f.sha256.empty()) {
                w.key((f.container == "iso" ? "" : f.container) + f.path).value(f.sha256);
            }
        }
        w.endObject();
        w.endObject();
    });

    // Observed inventory only: extension statistics and leading bytes. It makes
    // no claim about what a format is; see docs/asset-formats.md for that.
    struct Stat {
        std::uint64_t count = 0;
        std::uint64_t bytes = 0;
        std::map<std::string, std::uint64_t> heads;
        std::set<std::string> folders;
    };
    std::map<std::string, Stat> stats;
    for (const auto& f : report.files) {
        Stat& s = stats[extensionOf(f.path)];
        ++s.count;
        s.bytes += f.size;
        if (f.magicHex.size() >= 8) {
            ++s.heads[f.magicHex.substr(0, 8)];
        }
        const auto second = f.path.find('/', 1);
        s.folders.insert((f.container == "iso" ? std::string() : f.container) +
                         (second == std::string::npos ? std::string("/") : f.path.substr(0, second)));
    }
    writeJsonFile(dir / "formats.json", [&](json::JsonWriter& w) {
        w.beginObject();
        w.key("schema").value("p3fes.formats/1");
        w.key("note").value("observed statistics only; interpretation lives in docs/asset-formats.md");
        w.key("extensions").beginArray();
        for (const auto& [ext, s] : stats) {
            w.beginObject();
            w.key("extension").value(ext);
            w.key("count").value(s.count);
            w.key("bytes").value(s.bytes);
            std::vector<std::pair<std::string, std::uint64_t>> heads(s.heads.begin(), s.heads.end());
            std::stable_sort(heads.begin(), heads.end(),
                             [](const auto& a, const auto& b) { return a.second > b.second; });
            w.key("leading_bytes").beginArray();
            for (std::size_t i = 0; i < heads.size() && i < 4; ++i) {
                w.beginObject();
                w.key("hex").value(heads[i].first);
                w.key("ascii").value(magicAscii(heads[i].first));
                w.key("count").value(heads[i].second);
                w.endObject();
            }
            w.endArray();
            w.key("top_level_folders").beginArray();
            for (const auto& folder : s.folders) {
                w.value(folder);
            }
            w.endArray();
            w.endObject();
        }
        w.endArray();
        w.endObject();
    });
}

} // namespace p3fes::disc
