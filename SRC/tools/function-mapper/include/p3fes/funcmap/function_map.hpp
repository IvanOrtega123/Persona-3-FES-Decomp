// Maps functions named for one build of an executable (for example the USA
// SLUS_216.21 symbol list of Megami-Decomps/p3fes-decomp) onto another build of
// the same program (the European SLES_553.54), using only evidence found in the
// target binary.
//
// Method (documented in docs/eur-function-map.md):
//   1. Collect every JAL target of the target image. A JAL target is a place
//      the program itself calls, so it is a function entry in the target build.
//   2. For each reference function, every call target within maxAbsDelta gives
//      a candidate offset ("delta"). The reference functions in a window around
//      it vote for the deltas that would place them on a call target. The
//      function takes the window's dominant delta if that places it on a call
//      target; otherwise its best-voted candidate, if that has at least
//      minSupport votes and minShareOfTop of the dominant delta's votes. There is no running state, so one wrong guess
//      cannot drift into the rest of the map.
//   3. Grade each reference function:
//        SpanMatch    JAL target inside a run of at least minRunAnchors
//                     consecutive matches with the same delta: every span in the
//                     run has exactly the same length in both builds.
//        CallOnly     JAL target in a shorter run. Not trusted.
//        Interpolated not called directly, but the matches just before and after
//                     it are SpanMatch with one delta, so the span containing it
//                     has the same length in both builds.
//        Unmapped     none of the above (typically next to an insertion).
// Nothing here compares instruction bytes of the two builds; the reference
// build's binary is not required and not used.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::funcmap {

struct ReferenceSymbol {
    std::string name;
    std::uint32_t address = 0;
    std::string type; // "func", "data", ... from the "type:" annotation
};

// Parses splat-style lines: `name = 0xADDR; // type:func ...`. Comment lines and
// blank lines are skipped; malformed symbol lines throw io::FormatError.
[[nodiscard]] std::vector<ReferenceSymbol> parseSymbolAddrs(std::string_view text);

// Sorted, unique JAL targets that fall inside [base, base + image.size()).
[[nodiscard]] std::vector<std::uint32_t> collectCallTargets(const std::vector<std::uint8_t>& image,
                                                            std::uint32_t base);

// DiscoveredSize / DiscoveredOrder come from placeByDiscovery (below), not from mapFunctions.
enum class Evidence { SpanMatch, CallOnly, Interpolated, DiscoveredSize, DiscoveredOrder, Unmapped };
[[nodiscard]] std::string_view evidenceName(Evidence e);

struct MappedFunction {
    std::string name;
    std::uint32_t referenceAddress = 0;
    std::uint32_t targetAddress = 0; // 0 when unmapped
    std::int64_t delta = 0;
    Evidence evidence = Evidence::Unmapped;
    bool followsReturn = false;      // word at target-8 is `jr $ra`
};

struct DeltaRun {
    std::uint32_t referenceStart = 0;
    std::uint32_t referenceEnd = 0;  // address of the last function in the run
    std::int64_t delta = 0;
    std::uint32_t functions = 0;
};

struct MapParams {
    std::uint32_t windowRadius = 24;   // reference functions on each side that vote
    std::uint32_t minSupport = 8;      // votes (including the function itself) a delta needs; chance
                                       // agreement of 8 functions in a 49-function window is negligible
    std::int64_t maxAbsDelta = 0x10000; // largest shift considered between the builds
    double minShareOfTop = 0.5;        // a non-dominant delta needs this share of the dominant one's votes
    std::uint32_t minRunAnchors = 3;   // consecutive same-delta matches needed for span_match
};

struct FunctionMap {
    std::vector<MappedFunction> functions; // reference order
    std::vector<DeltaRun> runs;            // consecutive SpanMatch/Interpolated with one delta
};

// reference must contain function symbols only, sorted by address, unique.
[[nodiscard]] FunctionMap mapFunctions(const std::vector<ReferenceSymbol>& reference,
                                       const std::vector<std::uint32_t>& callTargets,
                                       const std::vector<std::uint8_t>& image, std::uint32_t base,
                                       const MapParams& params = {});

// Step 3 on its own: grades already-found matches (one optional delta per
// reference function). Exposed for testing and for other match sources.
[[nodiscard]] FunctionMap gradeMatches(const std::vector<ReferenceSymbol>& reference,
                                       const std::vector<std::optional<std::int64_t>>& found,
                                       const std::vector<std::uint8_t>& image, std::uint32_t base,
                                       std::uint32_t minRunAnchors = 3);

struct PlacementStats {
    std::uint32_t placedSize = 0;     // DiscoveredSize entries added
    std::uint32_t placedOrder = 0;    // DiscoveredOrder entries added
    std::uint32_t gapsSkipped = 0;    // unmapped stretches left alone (no unambiguous placement)
    std::uint32_t mappedConfirmed = 0; // SpanMatch/Interpolated/CallOnly targets that are discovered starts
    std::uint32_t mappedTotal = 0;
};

// Step 5 (after mapFunctions): places unmapped reference functions using function starts found
// in the target by control-flow discovery (compiler/function-analysis). For each stretch of
// unmapped functions between two SpanMatch/Interpolated neighbours L and R:
//   * if the target has exactly as many discovered starts strictly between L and R as the
//     stretch has functions, they are paired in order. A pair whose span (distance to the next
//     function) is equal in both builds is DiscoveredSize, otherwise DiscoveredOrder;
//   * if the target has more starts (code inserted in the target build), the stretch is placed
//     only when one order-preserving pairing, and only one, gives every function an equal span
//     (all DiscoveredSize);
//   * otherwise the stretch stays unmapped.
// `discoveredStarts` must be sorted and unique.
PlacementStats placeByDiscovery(FunctionMap& map, const std::vector<std::uint32_t>& discoveredStarts,
                                const std::vector<std::uint8_t>& image, std::uint32_t base);

} // namespace p3fes::funcmap
