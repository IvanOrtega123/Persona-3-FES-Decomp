#include "p3fes/disc/sector_map.hpp"

#include "p3fes/io/byte_source.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace p3fes::disc {

namespace fs = std::filesystem;

namespace {

struct Extent {
    std::uint64_t first = 0;  // absolute sector
    std::uint64_t sectors = 0;
    std::uint32_t size = 0;
    const ExtractedFile* file = nullptr;
};

bool allZero(std::span<const std::uint8_t> b)
{
    return std::all_of(b.begin(), b.end(), [](std::uint8_t v) { return v == 0; });
}

// Writes `bytes` to `dest` unless an identical file is there; a different one is an error.
void writeOrVerify(const fs::path& dest, const std::string& bytes)
{
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        std::ifstream in(dest, std::ios::binary);
        std::ostringstream have;
        have << in.rdbuf();
        if (have.str() != bytes)
            throw std::runtime_error("refusing to overwrite a different existing file: " + dest.string());
        return;
    }
    fs::create_directories(dest.parent_path());
    fs::path temp = dest;
    temp += ".partial";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) throw io::IoError("cannot create " + temp.string());
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) throw io::IoError("cannot finish writing " + temp.string());
    }
    fs::rename(temp, dest);
}

} // namespace

SectorMapStats writeSectorMap(const io::ByteSource& image, const ExtractReport& report, const fs::path& outputDir,
                              const std::function<void(const std::string&)>& log)
{
    SectorMapStats st;
    st.imageSectors = (image.size() + kSectorSize - 1) / kSectorSize;

    std::vector<Extent> extents;
    for (const auto& f : report.files) {
        if (f.output.empty() || f.size == 0) continue;
        if (f.imageOffset % kSectorSize != 0)
            throw std::runtime_error("sector map: file not sector aligned: " + f.container + f.path);
        extents.push_back({f.imageOffset / kSectorSize, (f.size + kSectorSize - 1) / kSectorSize, f.size, &f});
    }
    std::sort(extents.begin(), extents.end(), [](const Extent& a, const Extent& b) {
        return a.first != b.first ? a.first < b.first : a.sectors > b.sectors;
    });
    // Keep extents that do not overlap an earlier one (duplicates of the same data are dropped;
    // the residue rule below still makes the sectors exact).
    std::vector<Extent> flat;
    std::uint64_t end = 0;
    for (const auto& e : extents) {
        if (!flat.empty() && e.first < end) continue;
        flat.push_back(e);
        end = e.first + e.sectors;
    }

    std::ostringstream map;
    map << kSectorMapMagic << '\n' << "image-sectors " << st.imageSectors << '\n';
    for (const auto& f : report.files)
        if (f.container == "iso")
            map << "entry " << f.lba << ' ' << f.size << ' ' << f.rawName << ' ' << f.path << '\n';
    for (const auto& e : flat) map << "file " << e.first << ' ' << e.size << ' ' << e.file->output << '\n';

    std::string residue;
    std::vector<std::uint8_t> buf(kSectorSize);
    std::uint64_t runStart = 0, runCount = 0, runIndex = 0;
    auto flush = [&] {
        if (runCount) map << "residue " << runStart << ' ' << runCount << ' ' << runIndex << '\n';
        runCount = 0;
    };
    auto keep = [&](std::uint64_t s) {
        if (runCount && runStart + runCount == s) {
            ++runCount;
        } else {
            flush();
            runStart = s;
            runCount = 1;
            runIndex = st.residueSectors;
        }
        residue.append(reinterpret_cast<const char*>(buf.data()), kSectorSize);
        ++st.residueSectors;
    };
    // `valid` bytes of sector s come from a file; the rest must be zero or the sector is kept.
    auto check = [&](std::uint64_t s, std::uint32_t valid) {
        std::fill(buf.begin(), buf.end(), std::uint8_t{0});
        const std::uint64_t off = s * kSectorSize;
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(kSectorSize, image.size() - off));
        image.read(off, std::span<std::uint8_t>(buf.data(), n));
        if (allZero(std::span<const std::uint8_t>(buf).subspan(valid))) {
            if (valid == 0) ++st.zeroSectors;
            return;
        }
        keep(s);
    };

    std::uint64_t s = 0;
    std::size_t next = 0;
    std::uint64_t reported = 0;
    while (s < st.imageSectors) {
        if (next < flat.size() && flat[next].first == s) {
            const auto& e = flat[next++];
            const std::uint64_t full = e.size / kSectorSize;
            st.coveredSectors += e.sectors;
            s += full;
            if (e.sectors > full) check(s++, e.size % kSectorSize);
            continue;
        }
        check(s++, 0);
        if (s - reported >= 262144) {
            reported = s;
            if (log) log("sector map: " + std::to_string(s) + " / " + std::to_string(st.imageSectors) + " sectors");
        }
    }
    flush();

    writeOrVerify(outputDir / "sectors" / "residue.bin", residue);
    writeOrVerify(outputDir / "sectors" / "disc.map", map.str());
    if (log)
        log("sector map: " + std::to_string(st.coveredSectors) + " sectors from files, " +
            std::to_string(st.residueSectors) + " kept in residue.bin, " + std::to_string(st.zeroSectors) +
            " zero");
    return st;
}

} // namespace p3fes::disc
