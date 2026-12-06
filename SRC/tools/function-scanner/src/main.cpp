// p3fes-funcscan: finds functions in an R5900 ELF by following control flow from its entry
// point (compiler/function-analysis) and writes them as JSON.
//
//   p3fes-funcscan <elf> <out.json>
//
// The ELF is only read. Every function carries the evidence for its start; see
// docs/function-discovery.md.

#include "p3fes/analysis/function_discovery.hpp"
#include "p3fes/elf/elf32.hpp"
#include "p3fes/json/json_writer.hpp"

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

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "usage: p3fes-funcscan <elf> <out.json>\n";
        return 2;
    }
    try {
        const io::FileSource src(argv[1]);
        const auto elfFile = elf::ElfFile::parse(src);
        std::uint32_t base = 0;
        const auto image = elfFile.loadImage(&base);
        analysis::DiscoveryOptions options;
        options.entry = elfFile.header().entry;
        const auto d = analysis::discoverFunctions(image, base, options);

        std::map<std::string, std::uint64_t> byEvidence;
        std::uint64_t clean = 0, returns = 0, contiguous = 0, unresolved = 0, overlaps = 0;
        for (std::size_t i = 0; i < d.functions.size(); ++i) {
            const auto& f = d.functions[i];
            ++byEvidence[std::string(analysis::toString(f.evidence))];
            clean += f.clean;
            returns += f.returns;
            contiguous += f.contiguous;
            unresolved += f.unresolvedIndirectJumps;
            if (i + 1 < d.functions.size() && f.end > d.functions[i + 1].start) ++overlaps;
        }

        std::ofstream o(argv[2], std::ios::binary | std::ios::trunc);
        if (!o) throw std::runtime_error(std::string("cannot write ") + argv[2]);
        json::JsonWriter w(o);
        w.beginObject();
        w.key("schema").value("p3fes.functions/1");
        w.key("method").value("recursive descent from the entry point; see docs/function-discovery.md");
        w.key("entry").value(hex32(options.entry));
        w.key("code_end").value(hex32(d.codeEnd));
        w.key("summary").beginObject();
        w.key("functions").value(static_cast<std::uint64_t>(d.functions.size()));
        w.key("by_evidence").beginObject();
        for (const auto& [k, v] : byEvidence) w.key(k).value(v);
        w.endObject();
        w.key("clean").value(clean);
        w.key("returns").value(returns);
        w.key("contiguous").value(contiguous);
        w.key("overlapping_next").value(overlaps);
        w.key("unresolved_indirect_jumps").value(unresolved);
        w.key("jump_tables").value(static_cast<std::uint64_t>(d.jumpTables.size()));
        w.endObject();
        w.key("functions").beginArray();
        for (const auto& f : d.functions) {
            w.beginObject();
            w.key("start").value(hex32(f.start));
            w.key("end").value(hex32(f.end));
            w.key("evidence").value(analysis::toString(f.evidence));
            w.key("call_sites").value(f.callSites);
            w.key("returns").value(f.returns);
            w.key("clean").value(f.clean);
            w.key("contiguous").value(f.contiguous);
            w.key("unresolved_indirect_jumps").value(f.unresolvedIndirectJumps);
            w.endObject();
        }
        w.endArray();
        w.key("jump_tables").beginArray();
        for (const auto& t : d.jumpTables) {
            w.beginObject();
            w.key("jr").value(hex32(t.jumpAddress));
            w.key("table").value(hex32(t.tableAddress));
            w.key("entries").value(t.entries);
            w.endObject();
        }
        w.endArray();
        w.endObject();
        w.finish();

        std::cout << "functions: " << d.functions.size() << " (code ends at " << hex32(d.codeEnd) << ")\n";
        for (const auto& [k, v] : byEvidence) std::cout << "  " << k << ": " << v << '\n';
        std::cout << "clean: " << clean << ", returning: " << returns << ", contiguous: " << contiguous
                  << ", overlapping the next: " << overlaps << '\n'
                  << "jump tables: " << d.jumpTables.size() << ", unresolved indirect jumps: " << unresolved << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
