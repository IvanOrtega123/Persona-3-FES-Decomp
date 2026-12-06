#include "p3fes/iop/virtual_disc.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>

namespace p3fes::iop {
namespace {

std::string upper(std::string_view s)
{
    std::string r(s);
    std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return r;
}

} // namespace

VirtualDisc::VirtualDisc(std::filesystem::path root) : root_(std::move(root)) {}

std::optional<std::string> VirtualDisc::discRelativePath(std::string_view p)
{
    const auto colon = p.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    const std::string device = upper(p.substr(0, colon));
    if (device != "CDROM0" && device != "CDROM") return std::nullopt;
    std::string rest(p.substr(colon + 1));
    if (const auto semi = rest.rfind(';'); semi != std::string::npos) rest.erase(semi);
    std::replace(rest.begin(), rest.end(), '\\', '/');
    while (!rest.empty() && rest.front() == '/') rest.erase(rest.begin());
    if (rest.empty()) return std::nullopt;
    // Refuse parent references: a guest path must never leave the disc root.
    for (std::size_t start = 0; start <= rest.size();) {
        const auto end = std::min(rest.find('/', start), rest.size());
        if (rest.compare(start, end - start, "..") == 0) return std::nullopt;
        start = end + 1;
    }
    return upper(rest);
}

std::optional<std::filesystem::path> VirtualDisc::resolve(std::string_view devicePath) const
{
    if (!present()) return std::nullopt;
    const auto rel = discRelativePath(devicePath);
    if (!rel) return std::nullopt;
    std::filesystem::path cur = root_;
    std::error_code ec;
    std::size_t start = 0;
    while (start < rel->size()) {
        const auto end = std::min(rel->find('/', start), rel->size());
        const std::string part = rel->substr(start, end - start);
        start = end + 1;
        if (part.empty()) continue;
        std::optional<std::filesystem::path> match;
        for (const auto& e : std::filesystem::directory_iterator(cur, ec)) {
            if (upper(e.path().filename().string()) == part) {
                match = e.path();
                break;
            }
        }
        if (ec || !match) return std::nullopt;
        cur = *match;
    }
    if (!std::filesystem::is_regular_file(cur, ec)) return std::nullopt;
    return cur;
}

std::optional<std::vector<std::uint8_t>> VirtualDisc::read(std::string_view devicePath) const
{
    const auto p = resolve(devicePath);
    if (!p) return std::nullopt;
    std::ifstream f(*p, std::ios::binary);
    if (!f) return std::nullopt;
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace p3fes::iop
