// p3fes-disasm: prints R5900 disassembly of an address range of an ELF's loaded image.
//
//   p3fes-disasm <elf> <start> <end|+count> [--symbols <symbol_addrs.txt>]
//
// <start>/<end> are hexadecimal guest addresses (end exclusive); +count is a number of
// instructions. With --symbols, function names from a splat-style symbol file label their
// addresses and jal targets. The ELF and symbol file are only read.

#include "p3fes/elf/elf32.hpp"
#include "p3fes/io/byte_source.hpp"
#include "p3fes/mips/r5900.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <sstream>
#include <string>

using namespace p3fes;

namespace {

std::uint32_t parseHex(const std::string& s)
{
    std::size_t used = 0;
    const unsigned long v = std::stoul(s, &used, 16);
    if (used != s.size() || v > 0xFFFFFFFFul) throw std::invalid_argument("bad hex number: " + s);
    return static_cast<std::uint32_t>(v);
}

std::map<std::uint32_t, std::string> loadSymbols(const std::string& path)
{
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path);
    std::map<std::uint32_t, std::string> out;
    const std::regex line(R"(^\s*([A-Za-z_.$][\w.$]*)\s*=\s*0x([0-9A-Fa-f]+)\s*;)");
    std::string text;
    while (std::getline(in, text)) {
        std::smatch m;
        if (std::regex_search(text, m, line)) out.emplace(static_cast<std::uint32_t>(std::stoul(m[2], nullptr, 16)), m[1]);
    }
    return out;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 4 && argc != 6) {
        std::cerr << "usage: p3fes-disasm <elf> <start> <end|+count> [--symbols <symbol_addrs.txt>]\n";
        return 2;
    }
    try {
        const io::FileSource src(argv[1]);
        const auto elfFile = elf::ElfFile::parse(src);
        std::uint32_t base = 0;
        const auto image = elfFile.loadImage(&base);
        std::map<std::uint32_t, std::string> symbols;
        if (argc == 6) {
            if (std::string(argv[4]) != "--symbols") throw std::invalid_argument("unknown option " + std::string(argv[4]));
            symbols = loadSymbols(argv[5]);
        }

        const std::uint32_t start = parseHex(argv[2]) & ~3u;
        const std::string endArg = argv[3];
        const std::uint32_t end = endArg.size() > 1 && endArg[0] == '+'
                                      ? start + 4u * static_cast<std::uint32_t>(std::stoul(endArg.substr(1)))
                                      : parseHex(endArg);
        const std::uint64_t limit = static_cast<std::uint64_t>(base) + image.size();
        if (start < base || end > limit || end < start) throw std::out_of_range("range outside the loaded image");

        for (std::uint32_t a = start; a < end; a += 4) {
            if (auto it = symbols.find(a); it != symbols.end()) std::cout << '\n' << it->second << ":\n";
            const std::uint32_t word = io::loadLe32(image, a - base);
            const auto insn = mips::decode(word, a);
            char head[32];
            std::snprintf(head, sizeof head, "%08X: %08X  ", a, word);
            std::cout << head << mips::format(insn);
            if (const auto t = mips::directTarget(insn)) {
                if (auto it = symbols.find(*t); it != symbols.end()) std::cout << "  <" << it->second << '>';
            }
            if (insn.nonCanonical) std::cout << "  ; non-canonical encoding";
            std::cout << '\n';
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
