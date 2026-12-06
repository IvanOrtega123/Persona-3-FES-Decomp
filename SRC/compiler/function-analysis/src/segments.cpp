#include "p3fes/analysis/segments.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <string>

namespace p3fes::analysis {

std::string_view toString(SegmentKind k) noexcept
{
    switch (k) {
    case SegmentKind::Code: return "code";
    case SegmentKind::Padding: return "padding";
    case SegmentKind::JumpTable: return "jump_table";
    case SegmentKind::Bss: return "bss";
    case SegmentKind::Zero: return "zero";
    case SegmentKind::String: return "string";
    case SegmentKind::Pointer: return "pointer";
    case SegmentKind::Float: return "float";
    case SegmentKind::Unknown: return "unknown";
    }
    return "?";
}

bool isObserved(SegmentKind k) noexcept
{
    return k == SegmentKind::Code || k == SegmentKind::Padding || k == SegmentKind::JumpTable || k == SegmentKind::Bss;
}

namespace {

bool printable(std::uint8_t c)
{
    return (c >= 0x20 && c < 0x7F) || c == '\n' || c == '\t' || c == '\r';
}

} // namespace

std::vector<Segment> classifySegments(std::span<const std::uint8_t> image, std::uint32_t base, const Discovery& discovery,
                                      const SegmentOptions& options)
{
    const std::size_t n = image.size();
    std::vector<SegmentKind> kind(n, SegmentKind::Unknown);
    std::vector<bool> fixed(n, false);
    auto mark = [&](std::uint64_t b, std::uint64_t e, SegmentKind k) {
        b = std::max<std::uint64_t>(b, base);
        e = std::min<std::uint64_t>(e, std::uint64_t{base} + n);
        for (std::uint64_t a = b; a < e; ++a) {
            if (fixed[a - base]) continue;
            kind[a - base] = k;
            fixed[a - base] = true;
        }
    };

    // Observed kinds first; earlier marks win.
    for (const auto& f : discovery.functions) mark(f.start, f.end, SegmentKind::Code);
    for (const auto& t : discovery.jumpTables) mark(t.tableAddress, std::uint64_t{t.tableAddress} + 4ull * t.entries, SegmentKind::JumpTable);
    if (options.bssEnd > options.bssBegin) mark(options.bssBegin, options.bssEnd, SegmentKind::Bss);

    auto word = [&](std::size_t off) {
        return static_cast<std::uint32_t>(image[off]) | (static_cast<std::uint32_t>(image[off + 1]) << 8) |
               (static_cast<std::uint32_t>(image[off + 2]) << 16) | (static_cast<std::uint32_t>(image[off + 3]) << 24);
    };

    // Zero words between two code ranges inside the code region: alignment padding.
    for (std::size_t off = 0; off + 4 <= n; off += 4) {
        if (fixed[off] || base + off >= discovery.codeEnd || word(off) != 0) continue;
        std::size_t e = off;
        while (e + 4 <= n && !fixed[e] && word(e) == 0) e += 4;
        const bool codeBefore = off >= 4 && kind[off - 4] == SegmentKind::Code;
        const bool codeAfter = e < n && kind[e] == SegmentKind::Code;
        if (codeBefore && codeAfter) mark(base + off, base + e, SegmentKind::Padding);
        off = e - 4;
    }

    // Heuristic kinds on the remaining aligned words.
    for (std::size_t off = 0; off + 4 <= n;) {
        if (fixed[off]) {
            off += 4;
            continue;
        }
        // NUL-terminated printable run starting at a word boundary.
        std::size_t e = off;
        while (e < n && !fixed[e] && printable(image[e])) ++e;
        if (e < n && !fixed[e] && image[e] == 0 && e - off >= options.minString) {
            std::size_t end = e + 1;
            while (end % 4 != 0 && end < n && !fixed[end] && image[end] == 0) ++end;
            mark(base + off, base + end, SegmentKind::String);
            off = (end + 3) & ~std::size_t{3};
            continue;
        }
        // Zero run.
        std::size_t z = off;
        while (z + 4 <= n && !fixed[z] && word(z) == 0) z += 4;
        if (z - off >= options.minZeroRun) {
            mark(base + off, base + z, SegmentKind::Zero);
            off = z;
            continue;
        }
        const std::uint32_t w = word(off);
        if (w >= base && w < base + n && (w & 3u) == 0) {
            mark(base + off, base + off + 4, SegmentKind::Pointer);
        } else {
            const float f = std::bit_cast<float>(w);
            const float a = std::fabs(f);
            if (std::isfinite(f) && a >= 1.0e-4f && a <= 1.0e6f && (w & 0xFFu) == 0)
                mark(base + off, base + off + 4, SegmentKind::Float);
        }
        off += 4;
    }

    std::vector<Segment> out;
    for (std::size_t off = 0; off < n;) {
        std::size_t e = off + 1;
        while (e < n && kind[e] == kind[off]) ++e;
        out.push_back({static_cast<std::uint32_t>(base + off), static_cast<std::uint32_t>(base + e), kind[off]});
        off = e;
    }
    return out;
}

std::string checkSegments(const std::vector<Segment>& segments, const Discovery& discovery)
{
    auto kindAt = [&](std::uint32_t a) {
        auto it = std::upper_bound(segments.begin(), segments.end(), a, [](std::uint32_t x, const Segment& s) { return x < s.begin; });
        return it == segments.begin() ? SegmentKind::Unknown : std::prev(it)->kind;
    };
    char buf[128];
    for (const auto& f : discovery.functions) {
        for (std::uint32_t a = f.start; a < f.end; a += 4) {
            if (kindAt(a) != SegmentKind::Code) {
                std::snprintf(buf, sizeof buf, "function 0x%08x: word 0x%08x is not in a code segment", f.start, a);
                return buf;
            }
        }
    }
    for (const auto& t : discovery.jumpTables) {
        for (std::uint32_t i = 0; i < t.entries; ++i) {
            if (kindAt(t.tableAddress + 4 * i) == SegmentKind::Code) {
                std::snprintf(buf, sizeof buf, "jump table 0x%08x overlaps code", t.tableAddress);
                return buf;
            }
        }
    }
    return {};
}

} // namespace p3fes::analysis
