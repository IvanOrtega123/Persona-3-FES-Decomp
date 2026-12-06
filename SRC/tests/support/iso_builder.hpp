// Builds small synthetic ISO 9660 and CVM images for parser tests. The images
// contain only test bytes written here; no game data is involved.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace p3fes::test {

struct IsoNode {
    std::string rawName;               // stored identifier, e.g. "FILE.BIN;1" or "DIR"
    bool isDirectory = false;
    std::vector<std::uint8_t> data;    // file contents
    std::vector<IsoNode> children;     // directory contents

    static IsoNode file(std::string name, std::vector<std::uint8_t> bytes)
    {
        IsoNode n;
        n.rawName = std::move(name);
        n.data = std::move(bytes);
        return n;
    }
    static IsoNode dir(std::string name, std::vector<IsoNode> kids)
    {
        IsoNode n;
        n.rawName = std::move(name);
        n.isDirectory = true;
        n.children = std::move(kids);
        return n;
    }
};

struct BuiltIso {
    std::vector<std::uint8_t> bytes;
    // Offset in bytes of the directory record of each node, keyed by its raw
    // names joined with '/', e.g. "SUB/DATA.BIN;1".
    std::map<std::string, std::size_t> recordOffset;
    std::map<std::string, std::uint32_t> lba;
    static constexpr std::size_t kPvdOffset = 16 * 2048;
};

BuiltIso buildIso(const std::vector<IsoNode>& rootChildren, const std::string& systemId = "PLAYSTATION");

// Wraps an ISO image in a CVMH header laid out as observed on the P3FES disc.
std::vector<std::uint8_t> wrapCvm(const std::vector<std::uint8_t>& iso);

std::vector<std::uint8_t> bytesOf(const std::string& s);

void putBoth32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v);

} // namespace p3fes::test
