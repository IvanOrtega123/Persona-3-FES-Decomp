#include "../support/test_framework.hpp"

#include "p3fes/funcmap/function_map.hpp"
#include "p3fes/io/byte_source.hpp"

using namespace p3fes;
using funcmap::Evidence;

namespace {

constexpr std::uint32_t kBase = 0x100000;

void put32(std::vector<std::uint8_t>& b, std::uint32_t addr, std::uint32_t v)
{
    if (addr < kBase || addr - kBase + 4 > b.size()) {
        throw std::out_of_range("test image write out of range");
    }
    const std::size_t at = addr - kBase;
    for (int i = 0; i < 4; ++i) b[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
}

std::uint32_t jal(std::uint32_t target) { return (3u << 26) | ((target >> 2) & 0x03FFFFFFu); }

// Reference build: F0..F10 with irregular sizes from 0x100000.
// Target build: same code, but 0x14 bytes are inserted after F4, so F5..F10 move by +0x14.
// F2 and F7 are never called directly; F10 is never called and has no anchor after it.
constexpr std::uint32_t kSizes[11] = {0x40, 0x24, 0x58, 0x30, 0x44, 0x2C, 0x60, 0x38, 0x48, 0x34, 0x50};
constexpr std::uint32_t kInsert = 0x14;

std::uint32_t refOf(int i)
{
    std::uint32_t a = kBase;
    for (int k = 0; k < i; ++k) a += kSizes[k];
    return a;
}
std::uint32_t targetOf(int i) { return refOf(i) + (i >= 5 ? kInsert : 0u); }

struct Scenario {
    std::vector<funcmap::ReferenceSymbol> reference;
    std::vector<std::uint8_t> image = std::vector<std::uint8_t>(0x1000, 0);
};

Scenario makeScenario()
{
    Scenario s;
    for (int i = 0; i <= 10; ++i) {
        s.reference.push_back({"F" + std::to_string(i), refOf(i), "func"});
    }
    for (int i = 1; i <= 10; ++i) {
        put32(s.image, targetOf(i) - 8, 0x03E00008u); // jr $ra before each function
    }
    std::uint32_t site = 0x100800;
    for (const int i : {0, 1, 3, 4, 5, 6, 8, 9}) {
        put32(s.image, site, jal(targetOf(i)));
        site += 8;
    }
    return s;
}

} // namespace

TEST_CASE("funcmap: parses splat symbol files")
{
    const auto syms = funcmap::parseSymbolAddrs(
        "// header comment\n"
        "func_00100008 = 0x00100008; // type:func\n"
        "\n"
        "H_Cursor_UpdateTask = 0x00100230; // type:func size:0x40\r\n"
        "g_value = 0x7D0000; // type:data\n"
        "no_type = 0x10;\n");
    CHECK_EQ(syms.size(), 4u);
    CHECK_EQ(syms[1].name, "H_Cursor_UpdateTask");
    CHECK_EQ(syms[1].address, 0x100230u);
    CHECK_EQ(syms[1].type, "func");
    CHECK_EQ(syms[2].type, "data");
    CHECK(syms[3].type.empty());
}

TEST_CASE("funcmap: rejects malformed symbol lines")
{
    CHECK_THROWS_AS(funcmap::parseSymbolAddrs("broken line\n"), io::FormatError);
    CHECK_THROWS_AS(funcmap::parseSymbolAddrs("x = 123;\n"), io::FormatError);
    CHECK_THROWS_AS(funcmap::parseSymbolAddrs("x = 0xZZ;\n"), io::FormatError);
    CHECK_THROWS_AS(funcmap::parseSymbolAddrs("1bad = 0x10;\n"), io::FormatError);
}

TEST_CASE("funcmap: collects JAL targets inside the image only")
{
    std::vector<std::uint8_t> img(0x100, 0);
    put32(img, 0x100000, jal(0x100040));
    put32(img, 0x100004, jal(0x100040)); // duplicate
    put32(img, 0x100008, jal(0x200000)); // outside
    put32(img, 0x10000C, (2u << 26) | (0x100080 >> 2)); // J, not JAL
    const auto t = funcmap::collectCallTargets(img, kBase);
    CHECK_EQ(t.size(), 1u);
    CHECK_EQ(t[0], 0x100040u);
}

TEST_CASE("funcmap: follows an insertion and grades evidence")
{
    const auto s = makeScenario();
    const auto targets = funcmap::collectCallTargets(s.image, kBase);
    funcmap::MapParams params;
    params.minSupport = 4; // the synthetic program only has 11 functions
    const auto map = funcmap::mapFunctions(s.reference, targets, s.image, kBase, params);
    const auto& f = map.functions;
    CHECK_EQ(f.size(), 11u);

    for (const int i : {0, 1, 3, 4}) {
        CHECK(f[static_cast<std::size_t>(i)].evidence == Evidence::SpanMatch);
        CHECK_EQ(f[static_cast<std::size_t>(i)].delta, 0);
    }
    for (const int i : {5, 6, 8, 9}) {
        CHECK(f[static_cast<std::size_t>(i)].evidence == Evidence::SpanMatch);
        CHECK_EQ(f[static_cast<std::size_t>(i)].delta, static_cast<std::int64_t>(kInsert));
    }
    CHECK(f[2].evidence == Evidence::Interpolated);
    CHECK_EQ(f[2].targetAddress, refOf(2));
    CHECK(f[7].evidence == Evidence::Interpolated);
    CHECK_EQ(f[7].targetAddress, targetOf(7));
    CHECK(f[10].evidence == Evidence::Unmapped);
    CHECK_EQ(f[10].targetAddress, 0u);
    CHECK(f[7].followsReturn);

    CHECK_EQ(map.runs.size(), 2u);
    CHECK_EQ(map.runs[0].delta, 0);
    CHECK_EQ(map.runs[0].functions, 5u);
    CHECK_EQ(map.runs[1].delta, static_cast<std::int64_t>(kInsert));
    CHECK_EQ(map.runs[1].functions, 5u);
}

TEST_CASE("funcmap: a match whose neighbours disagree is only CallOnly")
{
    const auto s = makeScenario();
    // F0, F1 at delta 0; F4 alone at delta 8; F6..F8 at delta 0x14.
    std::vector<std::optional<std::int64_t>> found(s.reference.size());
    found[0] = 0;
    found[1] = 0;
    found[4] = 8;
    found[6] = 0x14;
    found[7] = 0x14;
    found[8] = 0x14;
    const auto map = funcmap::gradeMatches(s.reference, found, s.image, kBase, /*minRunAnchors=*/2);
    const auto& f = map.functions;
    CHECK(f[9].evidence == Evidence::Unmapped);    // no anchor after it
    CHECK_THROWS_AS(funcmap::gradeMatches(s.reference, {}, s.image, kBase), std::invalid_argument);
    CHECK(f[0].evidence == Evidence::SpanMatch);
    CHECK(f[1].evidence == Evidence::SpanMatch);
    CHECK(f[4].evidence == Evidence::CallOnly);
    CHECK_EQ(f[4].delta, 8);
    CHECK(f[2].evidence == Evidence::Unmapped); // between delta 0 and delta 8
    CHECK(f[5].evidence == Evidence::Unmapped); // between delta 8 and delta 0x14
    CHECK(f[6].evidence == Evidence::SpanMatch);
}

TEST_CASE("funcmap: a pair of agreeing matches is not enough by default")
{
    const auto s = makeScenario();
    std::vector<std::optional<std::int64_t>> found(s.reference.size());
    found[0] = 0;
    found[1] = 0;            // run of 2: CallOnly with the default of 3
    found[3] = 0x14;
    found[4] = 0x14;
    found[5] = 0x14;         // run of 3: SpanMatch
    const auto map = funcmap::gradeMatches(s.reference, found, s.image, kBase);
    CHECK(map.functions[0].evidence == Evidence::CallOnly);
    CHECK(map.functions[1].evidence == Evidence::CallOnly);
    CHECK(map.functions[2].evidence == Evidence::Unmapped);
    CHECK(map.functions[4].evidence == Evidence::SpanMatch);
}

TEST_CASE("funcmap: runs that break link order are dropped")
{
    const auto s = makeScenario();
    std::vector<std::optional<std::int64_t>> found(s.reference.size());
    for (int i = 0; i <= 3; ++i) found[static_cast<std::size_t>(i)] = 0;  // 4 matches, delta 0
    for (int i = 4; i <= 6; ++i) found[static_cast<std::size_t>(i)] = -0x100; // 3 matches pointing back before F3
    for (int i = 7; i <= 10; ++i) found[static_cast<std::size_t>(i)] = 0; // 4 matches, delta 0
    const auto map = funcmap::gradeMatches(s.reference, found, s.image, kBase);
    for (int i = 4; i <= 6; ++i) CHECK(map.functions[static_cast<std::size_t>(i)].evidence == Evidence::Unmapped);
    CHECK(map.functions[3].evidence == Evidence::SpanMatch);
    CHECK(map.functions[7].evidence == Evidence::SpanMatch);
}

TEST_CASE("funcmap: too few votes leave functions unmapped")
{
    const auto s = makeScenario();
    const auto map = funcmap::mapFunctions(s.reference, funcmap::collectCallTargets(s.image, kBase), s.image, kBase);
    for (const auto& f : map.functions) CHECK(f.evidence == Evidence::Unmapped); // default needs 8 votes
}

TEST_CASE("funcmap: requires sorted unique reference symbols")
{
    std::vector<funcmap::ReferenceSymbol> ref = {{"B", 0x100040, "func"}, {"A", 0x100000, "func"}};
    const std::vector<std::uint8_t> img(0x100, 0);
    CHECK_THROWS_AS(funcmap::mapFunctions(ref, {}, img, kBase), std::invalid_argument);
}

namespace {

// Reference A (0x1000, mapped to 0x1000), B (0x1100) and C (0x1180) unmapped, D (0x1200, mapped
// to 0x1300): the target build has 0x100 bytes more between A and D.
funcmap::FunctionMap placementScenario()
{
    funcmap::FunctionMap map;
    map.functions = {
        {"A", 0x1000, 0x1000, 0, funcmap::Evidence::SpanMatch, false},
        {"B", 0x1100, 0, 0, funcmap::Evidence::Unmapped, false},
        {"C", 0x1180, 0, 0, funcmap::Evidence::Unmapped, false},
        {"D", 0x1200, 0x1300, 0x100, funcmap::Evidence::SpanMatch, false},
    };
    return map;
}

} // namespace

TEST_CASE("funcmap placement: as many discovered starts as unmapped functions")
{
    auto map = placementScenario();
    const std::vector<std::uint8_t> noImage;
    const auto stats = funcmap::placeByDiscovery(map, {0x1000, 0x1100, 0x1180, 0x1300}, noImage, 0);
    CHECK_EQ(map.functions[1].targetAddress, 0x1100u);
    CHECK(map.functions[1].evidence == funcmap::Evidence::DiscoveredSize);   // span 0x80 in both
    CHECK_EQ(map.functions[2].targetAddress, 0x1180u);
    CHECK(map.functions[2].evidence == funcmap::Evidence::DiscoveredOrder);  // 0x80 vs 0x180
    CHECK_EQ(map.functions[2].delta, std::int64_t{0});
    CHECK_EQ(stats.placedSize, 1u);
    CHECK_EQ(stats.placedOrder, 1u);
    CHECK_EQ(stats.mappedTotal, 2u);
    CHECK_EQ(stats.mappedConfirmed, 2u);
}

TEST_CASE("funcmap placement: extra target starts need one exact span pairing")
{
    // 0x1140 is a function the reference list does not name (B's span covers it); 0x1200 is
    // inserted in the target build. Only B@0x1100 + C@0x1180 gives both an exact 0x80 span.
    auto map = placementScenario();
    const std::vector<std::uint8_t> noImage;
    const auto stats = funcmap::placeByDiscovery(map, {0x1100, 0x1140, 0x1180, 0x1200}, noImage, 0);
    CHECK_EQ(map.functions[1].targetAddress, 0x1100u);
    CHECK_EQ(map.functions[2].targetAddress, 0x1180u);
    CHECK(map.functions[1].evidence == funcmap::Evidence::DiscoveredSize);
    CHECK(map.functions[2].evidence == funcmap::Evidence::DiscoveredSize);
    CHECK_EQ(stats.placedSize, 2u);
    CHECK_EQ(stats.mappedConfirmed, 0u);
}

TEST_CASE("funcmap placement: ambiguous or missing starts stay unmapped")
{
    const std::vector<std::uint8_t> noImage;
    auto ambiguous = placementScenario();
    auto stats = funcmap::placeByDiscovery(ambiguous, {0x1100, 0x1180, 0x1200, 0x1280}, noImage, 0);
    CHECK(ambiguous.functions[1].evidence == funcmap::Evidence::Unmapped);
    CHECK(ambiguous.functions[2].evidence == funcmap::Evidence::Unmapped);
    CHECK_EQ(stats.gapsSkipped, 1u);

    auto fewer = placementScenario();
    stats = funcmap::placeByDiscovery(fewer, {0x1100}, noImage, 0);
    CHECK(fewer.functions[1].evidence == funcmap::Evidence::Unmapped);
    CHECK_EQ(stats.gapsSkipped, 1u);

    auto unsorted = placementScenario();
    CHECK_THROWS_AS(funcmap::placeByDiscovery(unsorted, {0x1180, 0x1100}, noImage, 0), std::invalid_argument);
}
