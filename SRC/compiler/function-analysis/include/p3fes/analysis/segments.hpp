// Classification of a loaded executable image into code and data kinds (docs/executable-analysis.md,
// "Segments"; continuation plan W1.2).
//
// Inputs are the image, the result of control-flow discovery and the BSS range confirmed at run
// time. The classifier never guesses code: only words reached by discovery are `code`. Everything
// else gets the most specific data kind its bytes support, with an evidence grade:
//
//   observed  - structural: code (reached by control flow), jump tables (read by a recognised
//               switch), bss (cleared by crt0), padding (zero words between functions)
//   heuristic - from the bytes alone: zero runs, NUL-terminated ASCII strings, words that point
//               into the image, IEEE floats in a plausible range; `unknown` when nothing fits
//
// Heuristic kinds are hints for analysis and for the JIT's code/data boundary checks, not facts.
#pragma once

#include "p3fes/analysis/function_discovery.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::analysis {

enum class SegmentKind : std::uint8_t { Code, Padding, JumpTable, Bss, Zero, String, Pointer, Float, Unknown };
std::string_view toString(SegmentKind k) noexcept;
bool isObserved(SegmentKind k) noexcept;

struct Segment {
    std::uint32_t begin = 0;
    std::uint32_t end = 0; // exclusive
    SegmentKind kind = SegmentKind::Unknown;
};

struct SegmentOptions {
    std::uint32_t bssBegin = 0, bssEnd = 0; // empty: no BSS range known
    std::uint32_t minZeroRun = 16;          // bytes of zero before a run counts as `zero`
    std::uint32_t minString = 4;            // printable characters before the NUL
};

// Segments cover [base, base + image.size()) without gaps or overlaps, sorted, adjacent segments of
// the same kind merged.
std::vector<Segment> classifySegments(std::span<const std::uint8_t> image, std::uint32_t base, const Discovery& discovery,
                                      const SegmentOptions& options);

// Consistency check used by tests and the tool: every function lies inside code segments and no
// jump table overlaps code. Returns a description of the first violation, or empty.
std::string checkSegments(const std::vector<Segment>& segments, const Discovery& discovery);

} // namespace p3fes::analysis
