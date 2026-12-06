#include "p3fes/funcmap/function_map.hpp"

#include "p3fes/io/byte_source.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <optional>
#include <stdexcept>
#include <cstdlib>
#include <limits>
#include <unordered_map>

namespace p3fes::funcmap {

namespace {

std::string_view trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool isIdentifier(std::string_view s)
{
    if (s.empty() || std::isdigit(static_cast<unsigned char>(s.front()))) return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || c == '.';
    });
}

constexpr std::uint32_t kJrRa = 0x03E00008u;

} // namespace

std::vector<ReferenceSymbol> parseSymbolAddrs(std::string_view text)
{
    std::vector<ReferenceSymbol> out;
    std::size_t pos = 0;
    std::size_t lineNo = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        ++lineNo;

        std::string_view comment;
        if (const auto c = line.find("//"); c != std::string_view::npos) {
            comment = line.substr(c + 2);
            line = line.substr(0, c);
        }
        line = trim(line);
        if (line.empty()) {
            if (end == text.size()) break;
            continue;
        }
        const auto eq = line.find('=');
        const auto semi = line.find(';');
        if (eq == std::string_view::npos || semi == std::string_view::npos || semi < eq) {
            throw io::FormatError("symbol file line " + std::to_string(lineNo) + ": expected 'name = 0xADDR;'");
        }
        const std::string_view name = trim(line.substr(0, eq));
        std::string_view value = trim(line.substr(eq + 1, semi - eq - 1));
        if (!isIdentifier(name) || value.size() < 3 || value[0] != '0' || (value[1] != 'x' && value[1] != 'X')) {
            throw io::FormatError("symbol file line " + std::to_string(lineNo) + ": bad name or address");
        }
        value.remove_prefix(2);
        std::uint32_t addr = 0;
        const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), addr, 16);
        if (ec != std::errc() || ptr != value.data() + value.size()) {
            throw io::FormatError("symbol file line " + std::to_string(lineNo) + ": bad address");
        }
        ReferenceSymbol sym;
        sym.name = std::string(name);
        sym.address = addr;
        if (const auto t = comment.find("type:"); t != std::string_view::npos) {
            auto rest = comment.substr(t + 5);
            const auto stop = rest.find_first_of(" \t\r");
            sym.type = std::string(rest.substr(0, stop));
        }
        out.push_back(std::move(sym));
        if (end == text.size()) break;
    }
    return out;
}

std::vector<std::uint32_t> collectCallTargets(const std::vector<std::uint8_t>& image, std::uint32_t base)
{
    std::vector<std::uint32_t> targets;
    const std::uint64_t limit = static_cast<std::uint64_t>(base) + image.size();
    for (std::size_t off = 0; off + 4 <= image.size(); off += 4) {
        const std::uint32_t w = io::loadLe32(image, off);
        if ((w >> 26) != 3) continue; // JAL
        const std::uint32_t pc = base + static_cast<std::uint32_t>(off);
        const std::uint32_t t = ((pc + 4) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
        if (t >= base && t < limit) targets.push_back(t);
    }
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
    return targets;
}

std::string_view evidenceName(Evidence e)
{
    switch (e) {
    case Evidence::SpanMatch: return "span_match";
    case Evidence::CallOnly: return "call_only";
    case Evidence::Interpolated: return "interpolated";
    case Evidence::DiscoveredSize: return "discovered_size";
    case Evidence::DiscoveredOrder: return "discovered_order";
    case Evidence::Unmapped: break;
    }
    return "unmapped";
}

FunctionMap mapFunctions(const std::vector<ReferenceSymbol>& reference,
                         const std::vector<std::uint32_t>& callTargets,
                         const std::vector<std::uint8_t>& image, std::uint32_t base, const MapParams& params)
{
    for (std::size_t i = 1; i < reference.size(); ++i) {
        if (reference[i].address <= reference[i - 1].address) {
            throw std::invalid_argument("reference symbols must be sorted and unique");
        }
    }
    const std::size_t n = reference.size();
    // Candidate deltas of each reference function: every call target within
    // maxAbsDelta of it.
    std::vector<std::vector<std::int64_t>> candidates(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::int64_t u = reference[i].address;
        const auto lo = std::lower_bound(callTargets.begin(), callTargets.end(),
                                         static_cast<std::uint32_t>(std::max<std::int64_t>(0, u - params.maxAbsDelta)));
        for (auto it = lo; it != callTargets.end() && static_cast<std::int64_t>(*it) <= u + params.maxAbsDelta; ++it) {
            candidates[i].push_back(static_cast<std::int64_t>(*it) - u);
        }
    }
    // Sliding-window vote: a delta counts once per reference function in the
    // window that it would place on a call target.
    std::unordered_map<std::int64_t, std::uint32_t> votes;
    auto add = [&](std::size_t j, int sign) {
        for (const auto dd : candidates[j]) {
            auto& v = votes[dd];
            v = static_cast<std::uint32_t>(static_cast<int>(v) + sign);
        }
    };
    const std::size_t r = params.windowRadius;
    std::size_t winLo = 0;
    std::size_t winHi = 0; // window is [winLo, winHi)
    std::vector<std::optional<std::int64_t>> found(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t wantLo = i > r ? i - r : 0;
        const std::size_t wantHi = std::min(n, i + r + 1);
        while (winHi < wantHi) add(winHi++, +1);
        while (winLo < wantLo) add(winLo++, -1);
        // The window's dominant delta (most votes; ties prefer the smaller magnitude).
        std::uint32_t top = 0;
        std::int64_t topDelta = 0;
        for (std::size_t j = winLo; j < winHi; ++j) {
            for (const auto dd : candidates[j]) {
                const std::uint32_t v = votes[dd];
                if (v > top || (v == top && std::llabs(dd) < std::llabs(topDelta))) {
                    top = v;
                    topDelta = dd;
                }
            }
        }
        const auto& mine = candidates[i];
        if (top >= params.minSupport && std::find(mine.begin(), mine.end(), topDelta) != mine.end()) {
            found[i] = topDelta;
            continue;
        }
        // Otherwise accept a strong runner-up (for example just after an insertion).
        std::uint32_t best = 0;
        std::optional<std::int64_t> bestDelta;
        for (const auto dd : mine) {
            const std::uint32_t v = votes[dd];
            if (v > best || (v == best && bestDelta && std::llabs(dd) < std::llabs(*bestDelta))) {
                best = v;
                bestDelta = dd;
            }
        }
        const double needed = std::max<double>(params.minSupport, params.minShareOfTop * top);
        if (bestDelta && best >= needed) found[i] = bestDelta;
    }
    return gradeMatches(reference, found, image, base, params.minRunAnchors);
}

FunctionMap gradeMatches(const std::vector<ReferenceSymbol>& reference,
                         const std::vector<std::optional<std::int64_t>>& found,
                         const std::vector<std::uint8_t>& image, std::uint32_t base,
                         std::uint32_t minRunAnchors)
{
    if (found.size() != reference.size()) {
        throw std::invalid_argument("one match slot per reference symbol is required");
    }
    const std::size_t n = reference.size();
    std::vector<bool> matched(n, false);
    std::vector<std::int64_t> delta(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (found[i]) {
            matched[i] = true;
            delta[i] = *found[i];
        }
    }
    FunctionMap map;
    map.functions.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        map.functions[i].name = reference[i].name;
        map.functions[i].referenceAddress = reference[i].address;
    }
    auto assign = [&](std::size_t i, Evidence e, std::int64_t d) {
        auto& f = map.functions[i];
        f.evidence = e;
        f.delta = d;
        f.targetAddress = static_cast<std::uint32_t>(f.referenceAddress + d);
    };

    // 1. Group matched functions into runs of consecutive matches with one delta.
    //    Inside a run every span has the same length in both builds.
    struct Run {
        std::size_t first, last; // reference indices of the first and last match
        std::int64_t delta;
        std::size_t matches;
        std::int64_t targetStart, targetEnd;
    };
    std::vector<std::size_t> anchors;
    for (std::size_t i = 0; i < n; ++i) {
        if (matched[i]) anchors.push_back(i);
    }
    std::vector<Run> runs;
    for (std::size_t k = 0; k < anchors.size();) {
        std::size_t e = k + 1;
        while (e < anchors.size() && delta[anchors[e]] == delta[anchors[k]]) ++e;
        const std::size_t first = anchors[k];
        const std::size_t last = anchors[e - 1];
        runs.push_back({first, last, delta[first], e - k,
                        static_cast<std::int64_t>(reference[first].address) + delta[first],
                        static_cast<std::int64_t>(reference[last].address) + delta[first]});
        k = e;
    }

    // 2. Both builds keep the link order of functions, so accepted runs must be
    //    in the same order in the target. Choose the order-consistent chain of
    //    long-enough runs that covers the most matches; drop the others.
    std::vector<std::size_t> chainScore(runs.size(), 0);
    std::vector<std::ptrdiff_t> chainPrev(runs.size(), -1);
    std::ptrdiff_t bestEnd = -1;
    for (std::size_t r = 0; r < runs.size(); ++r) {
        if (runs[r].matches < minRunAnchors) continue;
        chainScore[r] = runs[r].matches;
        for (std::size_t q = 0; q < r; ++q) {
            if (chainScore[q] == 0 || runs[q].targetEnd >= runs[r].targetStart) continue;
            if (chainScore[q] + runs[r].matches > chainScore[r]) {
                chainScore[r] = chainScore[q] + runs[r].matches;
                chainPrev[r] = static_cast<std::ptrdiff_t>(q);
            }
        }
        if (bestEnd < 0 || chainScore[r] > chainScore[static_cast<std::size_t>(bestEnd)]) {
            bestEnd = static_cast<std::ptrdiff_t>(r);
        }
    }
    std::vector<bool> accepted(runs.size(), false);
    for (std::ptrdiff_t r = bestEnd; r >= 0; r = chainPrev[static_cast<std::size_t>(r)]) {
        accepted[static_cast<std::size_t>(r)] = true;
    }

    // 3. Grade. Short runs stay CallOnly only if they fit between the accepted
    //    runs around them; anything contradicting the accepted order is dropped.
    std::vector<std::size_t> acceptedIdx;
    for (std::size_t r = 0; r < runs.size(); ++r) {
        if (accepted[r]) acceptedIdx.push_back(r);
    }
    std::size_t nextAccepted = 0;
    std::ptrdiff_t prevAccepted = -1;
    for (std::size_t r = 0; r < runs.size(); ++r) {
        if (accepted[r]) {
            for (std::size_t i = runs[r].first; i <= runs[r].last; ++i) {
                if (matched[i]) assign(i, Evidence::SpanMatch, runs[r].delta);
            }
            // Interpolate inside the run (same delta at both ends of each gap).
            for (std::size_t i = runs[r].first + 1; i < runs[r].last; ++i) {
                if (!matched[i]) assign(i, Evidence::Interpolated, runs[r].delta);
            }
            prevAccepted = static_cast<std::ptrdiff_t>(r);
            ++nextAccepted;
            continue;
        }
        const std::int64_t lowBound = prevAccepted >= 0 ? runs[static_cast<std::size_t>(prevAccepted)].targetEnd : -1;
        const std::int64_t highBound = nextAccepted < acceptedIdx.size() ? runs[acceptedIdx[nextAccepted]].targetStart
                                                                          : std::numeric_limits<std::int64_t>::max();
        if (runs[r].targetStart > lowBound && runs[r].targetEnd < highBound) {
            for (std::size_t i = runs[r].first; i <= runs[r].last; ++i) {
                if (matched[i]) assign(i, Evidence::CallOnly, runs[r].delta);
            }
        }
    }
    // 4. Final order check: CallOnly entries that would break strictly increasing
    //    target order (for example two short runs claiming the same entry) are dropped.
    std::int64_t lastTarget = -1;
    for (auto& f : map.functions) {
        if (f.evidence == Evidence::Unmapped) continue;
        if (static_cast<std::int64_t>(f.targetAddress) <= lastTarget) {
            if (f.evidence != Evidence::CallOnly) {
                throw std::logic_error("function map: accepted runs out of order");
            }
            f = MappedFunction{f.name, f.referenceAddress};
            continue;
        }
        lastTarget = f.targetAddress;
    }
    const std::uint64_t limit = static_cast<std::uint64_t>(base) + image.size();
    for (auto& f : map.functions) {
        if (f.evidence == Evidence::Unmapped) continue;
        if (f.targetAddress < base || f.targetAddress >= limit || (f.targetAddress & 3) != 0) {
            f.evidence = Evidence::Unmapped;
            f.targetAddress = 0;
            f.delta = 0;
            continue;
        }
        const std::size_t off = f.targetAddress - base;
        f.followsReturn = off >= 8 && io::loadLe32(image, off - 8) == kJrRa;
    }
    // Delta runs over SizeMatch and Interpolated functions.
    for (const auto& f : map.functions) {
        if (f.evidence != Evidence::SpanMatch && f.evidence != Evidence::Interpolated) continue;
        if (!map.runs.empty() && map.runs.back().delta == f.delta) {
            map.runs.back().referenceEnd = f.referenceAddress;
            ++map.runs.back().functions;
        } else {
            map.runs.push_back({f.referenceAddress, f.referenceAddress, f.delta, 1});
        }
    }
    return map;
}

PlacementStats placeByDiscovery(FunctionMap& map, const std::vector<std::uint32_t>& discoveredStarts,
                                const std::vector<std::uint8_t>& image, std::uint32_t base)
{
    if (!std::is_sorted(discoveredStarts.begin(), discoveredStarts.end()) ||
        std::adjacent_find(discoveredStarts.begin(), discoveredStarts.end()) != discoveredStarts.end()) {
        throw std::invalid_argument("placeByDiscovery: discovered starts must be sorted and unique");
    }
    PlacementStats stats;
    auto& fs = map.functions;
    const std::size_t n = fs.size();
    auto isDiscovered = [&](std::uint32_t a) {
        return std::binary_search(discoveredStarts.begin(), discoveredStarts.end(), a);
    };
    for (const auto& f : fs) {
        if (f.evidence == Evidence::Unmapped) continue;
        ++stats.mappedTotal;
        stats.mappedConfirmed += isDiscovered(f.targetAddress) ? 1u : 0u;
    }
    auto anchor = [&](std::size_t i) {
        return fs[i].evidence == Evidence::SpanMatch || fs[i].evidence == Evidence::Interpolated;
    };
    const std::uint64_t limit = static_cast<std::uint64_t>(base) + image.size();
    auto place = [&](std::size_t i, std::uint32_t target, Evidence e) {
        auto& f = fs[i];
        f.targetAddress = target;
        f.delta = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(f.referenceAddress);
        f.evidence = e;
        const std::uint64_t off = static_cast<std::uint64_t>(target) - base;
        f.followsReturn = target >= base && target < limit && off >= 8 && io::loadLe32(image, off - 8) == kJrRa;
        (e == Evidence::DiscoveredSize ? stats.placedSize : stats.placedOrder) += 1;
    };

    std::size_t i = 0;
    while (i < n) {
        if (fs[i].evidence != Evidence::Unmapped) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < n && fs[j].evidence == Evidence::Unmapped) ++j;
        const std::size_t k = j - i;
        if (i == 0 || j == n || !anchor(i - 1) || !anchor(j)) {
            ++stats.gapsSkipped;
            i = j;
            continue;
        }
        const std::uint32_t left = fs[i - 1].targetAddress;
        const std::uint32_t right = fs[j].targetAddress;
        const auto lo = std::upper_bound(discoveredStarts.begin(), discoveredStarts.end(), left);
        const auto hi = std::lower_bound(discoveredStarts.begin(), discoveredStarts.end(), right);
        const std::vector<std::uint32_t> d(lo, hi);
        std::vector<std::uint32_t> refSpan(k), tgtSpan(d.size());
        for (std::size_t m = 0; m < k; ++m) refSpan[m] = fs[i + m + 1].referenceAddress - fs[i + m].referenceAddress;
        for (std::size_t x = 0; x < d.size(); ++x) tgtSpan[x] = (x + 1 < d.size() ? d[x + 1] : right) - d[x];

        if (d.size() == k) {
            for (std::size_t m = 0; m < k; ++m) {
                place(i + m, d[m], refSpan[m] == tgtSpan[m] ? Evidence::DiscoveredSize : Evidence::DiscoveredOrder);
            }
        } else if (d.size() > k && d.size() <= 512) {
            // The target has more starts: functions inserted in the target build, or functions the
            // reference list does not name (their span is then counted in the preceding named
            // function). Reference function a may start at d[b] and end at any later boundary
            // (a discovered start or the right neighbour) at exactly its reference span; starts
            // between pairs are skipped. ways[a][b] counts (capped at 2) the ways to place
            // reference functions a.. using starts b..; the stretch is placed only if there is
            // exactly one way.
            const std::size_t dn = d.size();
            std::vector<std::uint32_t> bound(d);
            bound.push_back(right);
            std::vector<std::vector<std::uint8_t>> ways(k + 1, std::vector<std::uint8_t>(dn + 2, 0));
            for (std::size_t b = 0; b <= dn + 1; ++b) ways[k][b] = 1;
            auto endFor = [&](std::size_t a, std::size_t b) -> std::optional<std::size_t> {
                const std::uint32_t want = d[b] + refSpan[a];
                const auto it = std::lower_bound(bound.begin() + static_cast<std::ptrdiff_t>(b) + 1, bound.end(), want);
                if (it == bound.end() || *it != want) return std::nullopt;
                return static_cast<std::size_t>(it - bound.begin());
            };
            for (std::size_t a = k; a-- > 0;) {
                for (std::size_t b = dn; b-- > 0;) {
                    unsigned w = ways[a][b + 1];
                    if (const auto e = endFor(a, b)) w += ways[a + 1][*e];
                    ways[a][b] = static_cast<std::uint8_t>(std::min(w, 2u));
                }
            }
            if (ways[0][0] == 1) {
                std::size_t b = 0;
                for (std::size_t a = 0; a < k; ++a) {
                    for (;; ++b) {
                        const auto e = endFor(a, b);
                        if (e && ways[a + 1][*e] == 1) {
                            place(i + a, d[b], Evidence::DiscoveredSize);
                            b = *e;
                            break;
                        }
                    }
                }
            } else {
                ++stats.gapsSkipped;
            }
        } else {
            ++stats.gapsSkipped;
        }
        i = j;
    }
    return stats;
}

} // namespace p3fes::funcmap
