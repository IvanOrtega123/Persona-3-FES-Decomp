#include "p3fes/iop/disc_sectors.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

namespace p3fes::iop {

namespace fs = std::filesystem;

std::string normaliseIsoPath(std::string_view path)
{
    std::string s;
    for (const char c : path) s.push_back(c == '\\' ? '/' : static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    if (const auto semi = s.rfind(';'); semi != std::string::npos) s.erase(semi);
    if (s.empty() || s.front() != '/') s.insert(s.begin(), '/');
    return s;
}

std::optional<DiscSectors> DiscSectors::open(const fs::path& root, std::string& error)
{
    std::ifstream in(root / "sectors" / "disc.map");
    if (!in) {
        error = "no sector map at " + (root / "sectors" / "disc.map").string() + " (re-run p3fes-extract)";
        return std::nullopt;
    }
    DiscSectors d;
    d.root_ = root;
    std::string line;
    if (!std::getline(in, line) || line != "p3fes-sectors 1") {
        error = "sector map: unknown format";
        return std::nullopt;
    }
    unsigned n = 1;
    while (std::getline(in, line)) {
        ++n;
        std::istringstream ls(line);
        std::string kind;
        ls >> kind;
        auto rest = [&] {
            std::string r;
            std::getline(ls >> std::ws, r);
            return r;
        };
        if (kind == "image-sectors") {
            ls >> d.sectors_;
        } else if (kind == "entry") {
            Entry e;
            ls >> e.lba >> e.size >> e.rawName;
            e.path = rest();
            d.entries_.push_back(std::move(e));
        } else if (kind == "file") {
            std::uint64_t first = 0;
            FileExtent f;
            ls >> first >> f.size;
            f.output = rest();
            d.files_.emplace(first, std::move(f));
        } else if (kind == "residue") {
            std::uint64_t first = 0;
            ResidueRun r;
            ls >> first >> r.count >> r.index;
            d.residue_.emplace(first, r);
        } else {
            error = "sector map: unknown line " + std::to_string(n);
            return std::nullopt;
        }
        if (ls.fail()) {
            error = "sector map: malformed line " + std::to_string(n);
            return std::nullopt;
        }
    }
    d.residueFile_ = std::make_shared<std::ifstream>(root / "sectors" / "residue.bin", std::ios::binary);
    if (!*d.residueFile_) {
        error = "sector map: residue.bin missing";
        return std::nullopt;
    }
    return d;
}

const DiscSectors::Entry* DiscSectors::find(std::string_view isoPath) const
{
    const auto want = normaliseIsoPath(isoPath);
    for (const auto& e : entries_)
        if (normaliseIsoPath(e.path) == want) return &e;
    return nullptr;
}

std::optional<std::string> DiscSectors::readSector(std::uint64_t s, std::span<std::uint8_t> out) const
{
    std::fill(out.begin(), out.end(), std::uint8_t{0});
    if (auto it = residue_.upper_bound(s); it != residue_.begin()) {
        --it;
        if (s < it->first + it->second.count) {
            residueFile_->clear();
            residueFile_->seekg(static_cast<std::streamoff>((it->second.index + (s - it->first)) * kSectorSize));
            residueFile_->read(reinterpret_cast<char*>(out.data()), kSectorSize);
            if (!*residueFile_) return "disc sectors: residue.bin is short";
            return std::nullopt;
        }
    }
    if (auto it = files_.upper_bound(s); it != files_.begin()) {
        --it;
        const std::uint64_t offset = (s - it->first) * kSectorSize;
        if (offset < it->second.size) {
            if (openPath_ != it->second.output) {
                openFile_ = std::make_shared<std::ifstream>(root_ / fs::path(it->second.output), std::ios::binary);
                openPath_ = it->second.output;
            }
            if (!*openFile_) return "disc sectors: cannot open " + it->second.output;
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(kSectorSize, it->second.size - offset));
            openFile_->clear();
            openFile_->seekg(static_cast<std::streamoff>(offset));
            openFile_->read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(n));
            if (!*openFile_) return "disc sectors: " + it->second.output + " is shorter than the map says";
        }
    }
    return std::nullopt;
}

std::optional<std::string> DiscSectors::read(std::uint64_t lba, std::uint32_t count, std::span<std::uint8_t> out) const
{
    if (lba + count > sectors_ || lba + count < lba)
        return "disc sectors: read of " + std::to_string(count) + " sectors at " + std::to_string(lba) +
               " is outside the disc (" + std::to_string(sectors_) + " sectors)";
    if (out.size() < static_cast<std::size_t>(count) * kSectorSize) return "disc sectors: output buffer too small";
    for (std::uint32_t i = 0; i < count; ++i)
        if (auto err = readSector(lba + i, out.subspan(static_cast<std::size_t>(i) * kSectorSize, kSectorSize)))
            return err;
    return std::nullopt;
}

} // namespace p3fes::iop
