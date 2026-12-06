// p3fes-syscalls: lists every EE kernel call (`syscall` with a constant $v1) in an R5900 ELF.
//
//   p3fes-syscalls <elf> <out.json> [--symbols <symbol_addrs.txt>]
//
// Only syscall words inside functions found by control-flow discovery are counted, so data words
// that happen to equal 0x0000000C are not reported. The ELF and symbol file are only read.
// See docs/kernel-hle.md.

#include "p3fes/analysis/function_discovery.hpp"
#include "p3fes/analysis/syscall_census.hpp"
#include "p3fes/elf/elf32.hpp"
#include "p3fes/io/byte_source.hpp"
#include "p3fes/json/json_writer.hpp"
#include "p3fes/kernel/syscall_names.hpp"
#include "p3fes/symbols/symbol_file.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>

using namespace p3fes;

namespace {

std::string hex32(std::uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08x", v);
    return buf;
}

std::string numberText(std::int32_t n)
{
    char buf[16];
    if (n < 0) std::snprintf(buf, sizeof buf, "-0x%x", static_cast<unsigned>(-static_cast<std::int64_t>(n)));
    else std::snprintf(buf, sizeof buf, "0x%x", static_cast<unsigned>(n));
    return buf;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 5) {
        std::cerr << "usage: p3fes-syscalls <elf> <out.json> [--symbols <symbol_addrs.txt>]\n";
        return 2;
    }
    try {
        const io::FileSource src(argv[1]);
        const auto elfFile = elf::ElfFile::parse(src);
        std::uint32_t base = 0;
        const auto image = elfFile.loadImage(&base);
        symbols::SymbolTable syms;
        if (argc == 5) {
            if (std::string(argv[3]) != "--symbols") throw std::invalid_argument("unknown option " + std::string(argv[3]));
            syms = symbols::SymbolTable::load(argv[4]);
        }

        analysis::DiscoveryOptions dopt;
        dopt.entry = elfFile.header().entry;
        const auto disc = analysis::discoverFunctions(image, base, dopt);

        analysis::SyscallCensusOptions copt;
        copt.codeBegin = base;
        const auto all = analysis::findSyscallSites(image, base, copt);

        // Keep sites inside a discovered function; remember which.
        struct Site {
            analysis::SyscallSite site;
            std::uint32_t function;
        };
        std::vector<Site> sites;
        std::uint64_t outside = 0;
        for (const auto& s : all) {
            auto it = std::upper_bound(disc.functions.begin(), disc.functions.end(), s.address,
                                       [](std::uint32_t a, const analysis::DiscoveredFunction& f) { return a < f.start; });
            if (it == disc.functions.begin() || s.address >= std::prev(it)->end) {
                ++outside;
                continue;
            }
            sites.push_back({s, std::prev(it)->start});
        }

        auto fnName = [&](std::uint32_t start) {
            if (const auto* n = syms.exact(start)) return *n;
            char buf[24];
            std::snprintf(buf, sizeof buf, "func_%08X", start);
            return std::string(buf);
        };

        std::map<std::int32_t, std::vector<const Site*>> byNumber;
        std::vector<const Site*> unresolved;
        for (const auto& s : sites) {
            if (s.site.number) byNumber[*s.site.number].push_back(&s);
            else unresolved.push_back(&s);
        }

        std::ofstream o(argv[2], std::ios::binary | std::ios::trunc);
        if (!o) throw std::runtime_error(std::string("cannot write ") + argv[2]);
        json::JsonWriter w(o);
        w.beginObject();
        w.key("schema").value("p3fes.syscalls/1");
        w.key("method").value("syscall words inside discovered functions; $v1 from a constant in the same straight-line code (compiler/function-analysis/syscall_census)");
        w.key("summary").beginObject();
        w.key("sites").value(static_cast<std::uint64_t>(sites.size()));
        w.key("resolved").value(static_cast<std::uint64_t>(sites.size() - unresolved.size()));
        w.key("unresolved").value(static_cast<std::uint64_t>(unresolved.size()));
        w.key("distinct_numbers").value(static_cast<std::uint64_t>(byNumber.size()));
        w.key("syscall_words_outside_functions").value(outside);
        w.endObject();
        w.key("syscalls").beginArray();
        for (const auto& [num, list] : byNumber) {
            w.beginObject();
            w.key("number").value(numberText(num));
            if (const auto n = kernel::syscallName(num)) w.key("name").value(*n);
            else w.key("name").null();
            w.key("sites").beginArray();
            for (const auto* s : list) {
                w.beginObject();
                w.key("address").value(hex32(s->site.address));
                w.key("function").value(fnName(s->function));
                w.key("function_start").value(hex32(s->function));
                w.endObject();
            }
            w.endArray();
            w.endObject();
        }
        w.endArray();
        w.key("unresolved").beginArray();
        for (const auto* s : unresolved) {
            w.beginObject();
            w.key("address").value(hex32(s->site.address));
            w.key("function").value(fnName(s->function));
            w.endObject();
        }
        w.endArray();
        w.endObject();
        w.finish();

        std::cout << "syscall sites: " << sites.size() << " (" << unresolved.size() << " unresolved, " << outside
                  << " syscall words outside functions ignored)\n";
        for (const auto& [num, list] : byNumber) {
            const auto n = kernel::syscallName(num);
            std::cout << "  " << numberText(num) << "  " << (n ? std::string(*n) : std::string("<unknown>")) << "  x" << list.size()
                      << "  in " << fnName(list.front()->function) << '\n';
        }
        for (const auto* s : unresolved) std::cout << "  unresolved at " << hex32(s->site.address) << " in " << fnName(s->function) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
