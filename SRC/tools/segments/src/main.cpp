// p3fes-segments: classifies an R5900 executable image into code and data kinds (W1.2).
//
//   p3fes-segments <elf> <out.json> [--bss <begin> <end>] [--summary <summary.json>]
//
// <out.json> lists every segment (address ranges only, no bytes from the image). --summary writes
// a compact version suitable for the repository: code (with the padding between functions folded
// in), jump tables and bss exactly, and every stretch between them as one `data` range with the
// byte count of each heuristic kind inside it. See docs/executable-analysis.md, "Segments".

#include "p3fes/analysis/function_discovery.hpp"
#include "p3fes/analysis/segments.hpp"
#include "p3fes/elf/elf32.hpp"
#include "p3fes/io/byte_source.hpp"
#include "p3fes/json/json_writer.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

using namespace p3fes;

namespace {

std::string hex32(std::uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08x", v);
    return buf;
}

std::uint32_t parseAddress(const std::string& s)
{
    return static_cast<std::uint32_t>(std::stoul(s, nullptr, 0));
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: p3fes-segments <elf> <out.json> [--bss <begin> <end>] [--summary <summary.json>]\n";
        return 2;
    }
    try {
        analysis::SegmentOptions opt;
        std::string summaryPath;
        for (int i = 3; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--bss" && i + 2 < argc) {
                opt.bssBegin = parseAddress(argv[++i]);
                opt.bssEnd = parseAddress(argv[++i]);
            } else if (a == "--summary" && i + 1 < argc) {
                summaryPath = argv[++i];
            } else {
                throw std::invalid_argument("unknown or incomplete option " + a);
            }
        }
        const io::FileSource src(argv[1]);
        const auto elfFile = elf::ElfFile::parse(src);
        std::uint32_t base = 0;
        const auto image = elfFile.loadImage(&base);
        analysis::DiscoveryOptions dopt;
        dopt.entry = elfFile.header().entry;
        const auto disc = analysis::discoverFunctions(image, base, dopt);
        const auto segs = analysis::classifySegments(image, base, disc, opt);
        const std::string problem = analysis::checkSegments(segs, disc);

        std::map<analysis::SegmentKind, std::uint64_t> bytes;
        for (const auto& s : segs) bytes[s.kind] += s.end - s.begin;

        auto writeHeader = [&](json::JsonWriter& w, const char* schema) {
            w.key("schema").value(schema);
            w.key("image").beginObject();
            w.key("base").value(hex32(base));
            w.key("end").value(hex32(static_cast<std::uint32_t>(base + image.size())));
            w.key("code_end").value(hex32(disc.codeEnd));
            w.key("bss").value(opt.bssEnd > opt.bssBegin ? hex32(opt.bssBegin) + "-" + hex32(opt.bssEnd) : std::string("unknown"));
            w.endObject();
            w.key("check").value(problem.empty() ? std::string("ok") : problem);
            w.key("bytes_by_kind").beginObject();
            for (const auto& [k, n] : bytes) w.key(std::string(analysis::toString(k))).value(n);
            w.endObject();
        };

        {
            std::ofstream out(argv[2], std::ios::binary);
            if (!out) throw std::runtime_error("cannot write " + std::string(argv[2]));
            json::JsonWriter w(out);
            w.beginObject();
            writeHeader(w, "p3fes.segments/1");
            w.key("segments").beginArray();
            for (const auto& s : segs) {
                w.beginObject();
                w.key("begin").value(hex32(s.begin));
                w.key("end").value(hex32(s.end));
                w.key("kind").value(std::string(analysis::toString(s.kind)));
                w.key("evidence").value(analysis::isObserved(s.kind) ? "observed" : "heuristic");
                w.endObject();
            }
            w.endArray();
            w.endObject();
            w.finish();
        }

        std::size_t summaryRanges = 0;
        if (!summaryPath.empty()) {
            std::ofstream out(summaryPath, std::ios::binary);
            if (!out) throw std::runtime_error("cannot write " + summaryPath);
            json::JsonWriter w(out);
            w.beginObject();
            writeHeader(w, "p3fes.segments-summary/1");
            w.key("ranges").beginArray();
            for (std::size_t i = 0; i < segs.size();) {
                const auto& s = segs[i];
                if (s.kind == analysis::SegmentKind::Code || s.kind == analysis::SegmentKind::Padding) {
                    // Code with the alignment padding between functions folded in.
                    std::size_t j = i;
                    std::uint64_t padding = 0;
                    while (j < segs.size() && (segs[j].kind == analysis::SegmentKind::Code ||
                                               segs[j].kind == analysis::SegmentKind::Padding)) {
                        if (segs[j].kind == analysis::SegmentKind::Padding) padding += segs[j].end - segs[j].begin;
                        ++j;
                    }
                    w.beginObject();
                    w.key("begin").value(hex32(s.begin));
                    w.key("end").value(hex32(segs[j - 1].end));
                    w.key("kind").value("code");
                    w.key("padding_bytes").value(padding);
                    w.endObject();
                    i = j;
                    ++summaryRanges;
                    continue;
                }
                if (analysis::isObserved(s.kind)) {
                    w.beginObject();
                    w.key("begin").value(hex32(s.begin));
                    w.key("end").value(hex32(s.end));
                    w.key("kind").value(std::string(analysis::toString(s.kind)));
                    w.endObject();
                    ++i;
                    ++summaryRanges;
                    continue;
                }
                std::size_t j = i;
                std::map<analysis::SegmentKind, std::uint64_t> inner;
                while (j < segs.size() && !analysis::isObserved(segs[j].kind)) {
                    inner[segs[j].kind] += segs[j].end - segs[j].begin;
                    ++j;
                }
                w.beginObject();
                w.key("begin").value(hex32(s.begin));
                w.key("end").value(hex32(segs[j - 1].end));
                w.key("kind").value("data");
                w.key("heuristic_bytes").beginObject();
                for (const auto& [k, n] : inner) w.key(std::string(analysis::toString(k))).value(n);
                w.endObject();
                w.endObject();
                i = j;
                ++summaryRanges;
            }
            w.endArray();
            w.endObject();
            w.finish();
        }

        std::cout << segs.size() << " segments";
        if (!summaryPath.empty()) std::cout << ", " << summaryRanges << " summary ranges";
        std::cout << "; check: " << (problem.empty() ? "ok" : problem) << '\n';
        for (const auto& [k, n] : bytes) std::cout << "  " << analysis::toString(k) << ": " << n << " bytes\n";
        return problem.empty() ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
