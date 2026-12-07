#include "p3fes/libmc2/folder_card.hpp"

#include <chrono>
#include <fstream>
#include <system_error>

namespace p3fes::libmc2 {

namespace fs = std::filesystem;

namespace {

std::uint32_t clustersForFile(std::uintmax_t size)
{
    return static_cast<std::uint32_t>((size + FolderCard::kClusterSize - 1) / FolderCard::kClusterSize);
}

std::uint32_t clustersForDirectory(std::size_t entries)
{
    return static_cast<std::uint32_t>((entries + 2 + 1) / 2); // "." and ".." included
}

bool validComponent(std::string_view c)
{
    if (c == "." || c == "..") return false;
    for (const char ch : c) {
        const auto u = static_cast<unsigned char>(ch);
        if (u < 0x20 || u >= 0x7F) return false;
        switch (ch) {
        case '<': case '>': case ':': case '"': case '\\': case '|': case '?': case '*': return false;
        default: break;
        }
    }
    return true;
}

std::uint32_t directoryClusters(const fs::path& dir)
{
    std::uint32_t total = 0;
    std::size_t entries = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        ++entries;
        if (e.is_directory(ec)) total += directoryClusters(e.path());
        else total += clustersForFile(e.file_size(ec));
    }
    return total + clustersForDirectory(entries);
}

std::size_t entryCount(const fs::path& dir)
{
    std::size_t n = 0;
    std::error_code ec;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(dir, ec)) ++n;
    return n;
}

} // namespace

FolderCard::FolderCard(fs::path root) : root_(std::move(root))
{
    if (!fs::is_directory(root_)) throw std::invalid_argument("memory card folder does not exist: " + root_.string());
}

std::uint32_t FolderCard::usedClusters() const
{
    return directoryClusters(root_);
}

std::uint32_t FolderCard::freeClusters() const
{
    const auto used = usedClusters();
    return used >= kAllocatableClusters ? 0 : kAllocatableClusters - used;
}

CardError FolderCard::resolve(std::string_view path, fs::path& host, std::size_t* depth) const
{
    host = root_;
    std::size_t n = 0;
    std::size_t i = 0;
    while (i < path.size()) {
        if (path[i] == '/') {
            ++i;
            continue;
        }
        const auto j = path.find('/', i);
        const auto c = path.substr(i, j == std::string_view::npos ? std::string_view::npos : j - i);
        if (c.size() > kMaxName) return CardError::NameTooLong;
        if (!validComponent(c)) return CardError::Invalid;
        host /= std::string(c);
        ++n;
        if (j == std::string_view::npos) break;
        i = j + 1;
    }
    if (n == 0) return CardError::Invalid; // the root itself is not an entry
    if (depth) *depth = n;
    return CardError::None;
}

CardTime FolderCard::toCardTime(fs::file_time_type t)
{
    using namespace std::chrono;
    const auto sys = clock_cast<system_clock>(t);
    const auto jst = floor<seconds>(sys) + hours(9);
    const auto day = floor<days>(jst);
    const year_month_day ymd{day};
    const hh_mm_ss hms{jst - day};
    CardTime c;
    c.second = static_cast<std::uint8_t>(hms.seconds().count());
    c.minute = static_cast<std::uint8_t>(hms.minutes().count());
    c.hour = static_cast<std::uint8_t>(hms.hours().count());
    c.day = static_cast<std::uint8_t>(static_cast<unsigned>(ymd.day()));
    c.month = static_cast<std::uint8_t>(static_cast<unsigned>(ymd.month()));
    c.year = static_cast<std::uint16_t>(static_cast<int>(ymd.year()));
    return c;
}

CardError FolderCard::stat(std::string_view path, CardEntry& out) const
{
    fs::path host;
    if (const auto e = resolve(path, host); e != CardError::None) return e;
    std::error_code ec;
    const auto st = fs::status(host, ec);
    if (ec || !fs::exists(st)) return CardError::NotFound;
    out = {};
    out.directory = fs::is_directory(st);
    out.size = out.directory ? static_cast<std::uint32_t>(entryCount(host) + 2)
                             : static_cast<std::uint32_t>(fs::file_size(host, ec));
    out.mode = out.directory ? kDirectoryMode : kFileMode;
    const auto t = fs::last_write_time(host, ec);
    out.created = out.modified = ec ? CardTime{} : toCardTime(t);
    out.name = host.filename().string();
    return CardError::None;
}

CardError FolderCard::read(std::string_view path, std::uint32_t offset, std::uint32_t size, std::vector<std::uint8_t>& out) const
{
    CardEntry e;
    if (const auto r = stat(path, e); r != CardError::None) return r;
    if (e.directory) return CardError::IsDirectory;
    if (offset > e.size) return CardError::Invalid;
    std::uint32_t n = e.size - offset;
    if (size != 0 && size < n) n = size;
    fs::path host;
    resolve(path, host);
    std::ifstream in(host, std::ios::binary);
    if (!in) return CardError::Io;
    out.assign(n, 0);
    in.seekg(offset);
    in.read(reinterpret_cast<char*>(out.data()), n);
    return in.gcount() == static_cast<std::streamsize>(n) ? CardError::None : CardError::Io;
}

CardError FolderCard::write(std::string_view path, std::uint32_t offset, std::span<const std::uint8_t> data)
{
    CardEntry e;
    if (const auto r = stat(path, e); r != CardError::None) return r;
    if (e.directory) return CardError::IsDirectory;
    if (offset > e.size) return CardError::Invalid;
    const std::uint64_t end = std::uint64_t{offset} + data.size();
    if (end > e.size) {
        const auto grow = clustersForFile(end) - clustersForFile(e.size);
        if (grow > freeClusters()) return CardError::NoSpace;
    }
    fs::path host;
    resolve(path, host);
    std::fstream f(host, std::ios::binary | std::ios::in | std::ios::out);
    if (!f) return CardError::Io;
    f.seekp(offset);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return f ? CardError::None : CardError::Io;
}

CardError FolderCard::create(std::string_view path, bool directory)
{
    fs::path host;
    std::size_t depth = 0;
    if (const auto e = resolve(path, host, &depth); e != CardError::None) return e;
    std::error_code ec;
    if (fs::exists(host, ec)) return CardError::Exists;
    if (!fs::is_directory(host.parent_path(), ec)) return CardError::NotFound;
    if (directory && depth >= 2) return CardError::TooDeep;
    // The new entry may need one more cluster in its parent; a directory needs its own cluster.
    const auto parentEntries = entryCount(host.parent_path());
    std::uint32_t need = clustersForDirectory(parentEntries + 1) - clustersForDirectory(parentEntries);
    if (directory) need += clustersForDirectory(0);
    if (need > freeClusters()) return CardError::NoSpace;
    if (directory) {
        if (!fs::create_directory(host, ec)) return CardError::Io;
    } else {
        std::ofstream f(host, std::ios::binary);
        if (!f) return CardError::Io;
    }
    return CardError::None;
}

} // namespace p3fes::libmc2
