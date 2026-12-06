#include "iso_builder.hpp"

#include <cstring>
#include <stdexcept>

namespace p3fes::test {

namespace {
constexpr std::size_t kBlock = 2048;

void putLe32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}
void putBe32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (24 - 8 * i));
}
void putBoth16(std::vector<std::uint8_t>& b, std::size_t at, std::uint16_t v)
{
    b[at] = static_cast<std::uint8_t>(v);
    b[at + 1] = static_cast<std::uint8_t>(v >> 8);
    b[at + 2] = static_cast<std::uint8_t>(v >> 8);
    b[at + 3] = static_cast<std::uint8_t>(v);
}
void putText(std::vector<std::uint8_t>& b, std::size_t at, std::size_t width, const std::string& s)
{
    for (std::size_t i = 0; i < width; ++i) b[at + i] = i < s.size() ? static_cast<std::uint8_t>(s[i]) : ' ';
}

struct Layout {
    const IsoNode* node;
    std::string key;
    std::uint32_t lba = 0;
    std::uint32_t size = 0;
};

std::uint32_t blocksFor(std::size_t bytes) { return static_cast<std::uint32_t>((bytes + kBlock - 1) / kBlock); }

std::size_t recordLength(const std::string& name)
{
    std::size_t len = 33 + name.size();
    return len + (len & 1);
}

} // namespace

void putBoth32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    putLe32(b, at, v);
    putBe32(b, at + 4, v);
}

std::vector<std::uint8_t> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }

BuiltIso buildIso(const std::vector<IsoNode>& rootChildren, const std::string& systemId)
{
    IsoNode root = IsoNode::dir("", rootChildren);

    // Pass 1: assign extents. Directories first (one sector each), then file data.
    std::vector<Layout> dirs;
    std::vector<Layout> files;
    std::uint32_t next = 18;
    auto assignDirs = [&](auto& self, const IsoNode& d, const std::string& key) -> void {
        std::size_t bytes = 68; // "." and ".."
        for (const auto& c : d.children) bytes += recordLength(c.rawName);
        if (bytes > kBlock) throw std::runtime_error("test builder: directory exceeds one sector");
        dirs.push_back({&d, key, next++, static_cast<std::uint32_t>(kBlock)});
        for (const auto& c : d.children) {
            if (c.isDirectory) self(self, c, key.empty() ? c.rawName : key + "/" + c.rawName);
        }
    };
    assignDirs(assignDirs, root, "");
    auto assignFiles = [&](auto& self, const IsoNode& d, const std::string& key) -> void {
        for (const auto& c : d.children) {
            const std::string k = key.empty() ? c.rawName : key + "/" + c.rawName;
            if (c.isDirectory) {
                self(self, c, k);
            } else {
                files.push_back({&c, k, next, static_cast<std::uint32_t>(c.data.size())});
                next += std::max<std::uint32_t>(1, blocksFor(c.data.size()));
            }
        }
    };
    assignFiles(assignFiles, root, "");

    BuiltIso out;
    out.bytes.assign(static_cast<std::size_t>(next) * kBlock, 0);
    auto& b = out.bytes;
    std::map<const IsoNode*, std::pair<std::uint32_t, std::uint32_t>> extent;
    for (const auto& d : dirs) extent[d.node] = {d.lba, d.size};
    for (const auto& f : files) extent[f.node] = {f.lba, f.size};

    auto writeRecord = [&](std::size_t at, const std::string& name, std::uint32_t lba, std::uint32_t size,
                           bool isDir) {
        const std::size_t len = name.empty() ? 34 : recordLength(name);
        b[at] = static_cast<std::uint8_t>(len);
        putBoth32(b, at + 2, lba);
        putBoth32(b, at + 10, size);
        const std::uint8_t date[7] = {106, 11, 1, 13, 37, 4, 36};
        std::memcpy(&b[at + 18], date, 7);
        b[at + 25] = isDir ? 0x02 : 0x00;
        putBoth16(b, at + 28, 1);
        b[at + 32] = static_cast<std::uint8_t>(name.empty() ? 1 : name.size());
        if (!name.empty()) std::memcpy(&b[at + 33], name.data(), name.size());
        return len;
    };

    // Volume descriptors.
    const std::size_t pvd = BuiltIso::kPvdOffset;
    b[pvd] = 1;
    std::memcpy(&b[pvd + 1], "CD001", 5);
    b[pvd + 6] = 1;
    putText(b, pvd + 8, 32, systemId);
    putText(b, pvd + 40, 32, "TEST_VOLUME");
    putBoth32(b, pvd + 80, next);
    putBoth16(b, pvd + 120, 1);
    putBoth16(b, pvd + 124, 1);
    putBoth16(b, pvd + 128, static_cast<std::uint16_t>(kBlock));
    writeRecord(pvd + 156, "", dirs[0].lba, dirs[0].size, true);
    b[pvd + 156 + 33] = 0;
    std::memcpy(&b[pvd + 813], "2006110113370400", 16);
    const std::size_t term = 17 * kBlock;
    b[term] = 255;
    std::memcpy(&b[term + 1], "CD001", 5);
    b[term + 6] = 1;

    // Directories.
    for (std::size_t i = 0; i < dirs.size(); ++i) {
        const auto& d = dirs[i];
        std::size_t at = static_cast<std::size_t>(d.lba) * kBlock;
        at += writeRecord(at, "", d.lba, d.size, true);
        b[at - 34 + 33] = 0;
        const std::uint32_t parentLba = i == 0 ? d.lba : d.lba; // ".." is not interpreted by the parser
        const std::size_t dotdot = at;
        at += writeRecord(at, "", parentLba, d.size, true);
        b[dotdot + 33] = 1;
        for (const auto& c : d.node->children) {
            const auto [lba, size] = extent.at(&c);
            const std::string key = d.key.empty() ? c.rawName : d.key + "/" + c.rawName;
            out.recordOffset[key] = at;
            out.lba[key] = lba;
            at += writeRecord(at, c.rawName, lba, size, c.isDirectory);
        }
    }
    for (const auto& f : files) {
        if (!f.node->data.empty()) {
            std::memcpy(&b[static_cast<std::size_t>(f.lba) * kBlock], f.node->data.data(), f.node->data.size());
        }
    }
    return out;
}

std::vector<std::uint8_t> wrapCvm(const std::vector<std::uint8_t>& iso)
{
    std::vector<std::uint8_t> out(0x1800, 0);
    std::memcpy(out.data(), "CVMH", 4);
    const std::uint64_t headerLen = 0x7F4;
    const std::uint64_t total = out.size() + iso.size();
    for (int i = 0; i < 8; ++i) {
        out[0x04 + i] = static_cast<std::uint8_t>(headerLen >> (56 - 8 * i));
        out[0x1C + i] = static_cast<std::uint8_t>(total >> (56 - 8 * i));
    }
    const char* builder = "ROFSROFSBLD Test";
    std::memcpy(&out[0x34], builder, std::strlen(builder));
    std::memcpy(&out[0x800], "ZONE", 4);
    out.insert(out.end(), iso.begin(), iso.end());
    return out;
}

} // namespace p3fes::test
