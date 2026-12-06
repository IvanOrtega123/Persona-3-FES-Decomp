// p3fes-funcmap: maps a reference build's function symbols onto a target ELF.
//
//   p3fes-funcmap <target.elf> <reference symbol_addrs.txt> <out-dir>
//
// Writes <out-dir>/function_map.json (every reference function with its target
// address, delta and evidence grade), <out-dir>/delta_runs.json and
// <out-dir>/symbol_addrs_target.txt (mapped functions in splat format, names
// that were auto-generated from the reference address renamed to the target
// address). Inputs are only read.

#include "p3fes/analysis/function_discovery.hpp"
#include "p3fes/elf/elf32.hpp"
#include "p3fes/funcmap/function_map.hpp"
#include "p3fes/json/json_writer.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;
using namespace p3fes;

namespace {

std::string hex32(std::uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08x", v);
    return buf;
}

std::string signedHex(std::int64_t v)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%s0x%llx", v < 0 ? "-" : "+",
                  static_cast<unsigned long long>(v < 0 ? -v : v));
    return buf;
}

bool isAutoName(const std::string& name, std::uint32_t addr)
{
    char expected[32];
    std::snprintf(expected, sizeof expected, "func_%08x", addr);
    std::string lower = name;
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lower == expected;
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + p.string());
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "usage: p3fes-funcmap <target.elf> <reference symbol_addrs.txt> <out-dir>\n";
        return 2;
    }
    try {
        const io::FileSource src(argv[1]);
        const auto elfFile = elf::ElfFile::parse(src);
        std::uint32_t base = 0;
        const auto image = elfFile.loadImage(&base);

        std::vector<funcmap::ReferenceSymbol> funcs;
        for (auto& s : funcmap::parseSymbolAddrs(readText(argv[2]))) {
            if (s.type == "func") funcs.push_back(std::move(s));
        }
        std::sort(funcs.begin(), funcs.end(), [](const auto& a, const auto& b) { return a.address < b.address; });
        funcs.erase(std::unique(funcs.begin(), funcs.end(),
                                [](const auto& a, const auto& b) { return a.address == b.address; }),
                    funcs.end());

        const auto targets = funcmap::collectCallTargets(image, base);
        auto map = funcmap::mapFunctions(funcs, targets, image, base);

        // Step 5: place what the call-target alignment left unmapped, using function starts
        // found by control-flow discovery in the target itself.
        analysis::DiscoveryOptions discoveryOptions;
        discoveryOptions.entry = elfFile.header().entry;
        const auto discovery = analysis::discoverFunctions(image, base, discoveryOptions);
        std::vector<std::uint32_t> starts;
        starts.reserve(discovery.functions.size());
        for (const auto& f : discovery.functions) starts.push_back(f.start);
        const auto placement = funcmap::placeByDiscovery(map, starts, image, base);

        const fs::path out = argv[3];
        fs::create_directories(out);
        std::map<funcmap::Evidence, std::size_t> counts;
        std::size_t named = 0, namedMapped = 0;
        for (const auto& f : map.functions) {
            ++counts[f.evidence];
            const bool isNamed = !isAutoName(f.name, f.referenceAddress);
            named += isNamed;
            namedMapped += isNamed && f.evidence != funcmap::Evidence::Unmapped;
        }

        {
            std::ofstream o(out / "function_map.json", std::ios::binary | std::ios::trunc);
            json::JsonWriter w(o);
            w.beginObject();
            w.key("schema").value("p3fes.funcmap/2");
            w.key("method").value("JAL-target delta voting, run grading, then placement by discovered function starts; see docs/eur-function-map.md");
            w.key("reference_symbols").value(fs::path(argv[2]).filename().string());
            w.key("target_elf").value(fs::path(argv[1]).filename().string());
            w.key("call_targets").value(static_cast<std::uint64_t>(targets.size()));
            w.key("counts").beginObject();
            for (const auto e : {funcmap::Evidence::SpanMatch, funcmap::Evidence::Interpolated,
                                 funcmap::Evidence::CallOnly, funcmap::Evidence::DiscoveredSize,
                                 funcmap::Evidence::DiscoveredOrder, funcmap::Evidence::Unmapped}) {
                w.key(funcmap::evidenceName(e)).value(static_cast<std::uint64_t>(counts[e]));
            }
            w.endObject();
            w.key("discovery").beginObject();
            w.key("discovered_functions").value(static_cast<std::uint64_t>(discovery.functions.size()));
            w.key("code_end").value(hex32(discovery.codeEnd));
            w.key("mapped_before_placement").value(placement.mappedTotal);
            w.key("mapped_targets_that_are_discovered_starts").value(placement.mappedConfirmed);
            w.key("stretches_left_unmapped").value(placement.gapsSkipped);
            w.endObject();
            w.key("functions").beginArray();
            for (const auto& f : map.functions) {
                w.beginObject();
                w.key("name").value(f.name);
                w.key("reference").value(hex32(f.referenceAddress));
                w.key("target");
                if (f.evidence == funcmap::Evidence::Unmapped) w.null(); else w.value(hex32(f.targetAddress));
                w.key("delta");
                if (f.evidence == funcmap::Evidence::Unmapped) w.null(); else w.value(signedHex(f.delta));
                w.key("evidence").value(funcmap::evidenceName(f.evidence));
                w.key("follows_jr_ra").value(f.followsReturn);
                w.endObject();
            }
            w.endArray();
            w.endObject();
            w.finish();
        }
        {
            std::ofstream o(out / "delta_runs.json", std::ios::binary | std::ios::trunc);
            json::JsonWriter w(o);
            w.beginArray();
            for (const auto& r : map.runs) {
                w.beginObject();
                w.key("reference_start").value(hex32(r.referenceStart));
                w.key("reference_end").value(hex32(r.referenceEnd));
                w.key("delta").value(signedHex(r.delta));
                w.key("functions").value(r.functions);
                w.endObject();
            }
            w.endArray();
            w.finish();
        }
        {
            std::ofstream o(out / "symbol_addrs_target.txt", std::ios::binary | std::ios::trunc);
            o << "// Generated by p3fes-funcmap from " << fs::path(argv[2]).filename().string()
              << ". Do not edit; regenerate.\n// Format: name = 0xADDR; // type:func ref:<reference address> evidence:<grade>\n";
            for (const auto& f : map.functions) {
                if (f.evidence == funcmap::Evidence::Unmapped) continue;
                char addr[16];
                std::snprintf(addr, sizeof addr, "%08X", f.targetAddress);
                const std::string name = isAutoName(f.name, f.referenceAddress) ? "func_" + std::string(addr) : f.name;
                o << name << " = 0x" << addr << "; // type:func ref:" << hex32(f.referenceAddress)
                  << " evidence:" << funcmap::evidenceName(f.evidence) << '\n';
            }
        }

        std::cout << "call targets in target ELF: " << targets.size() << '\n'
                  << "reference functions:        " << map.functions.size() << " (" << named << " with real names)\n";
        for (const auto& [e, c] : counts) {
            std::cout << "  " << funcmap::evidenceName(e) << ": " << c << '\n';
        }
        std::cout << "named functions mapped:     " << namedMapped << " of " << named << '\n'
                  << "delta runs:                 " << map.runs.size() << '\n';
        for (const auto& r : map.runs) {
            if (r.functions >= 20) {
                std::cout << "  " << hex32(r.referenceStart) << ".." << hex32(r.referenceEnd) << "  "
                          << signedHex(r.delta) << "  (" << r.functions << " functions)\n";
            }
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
