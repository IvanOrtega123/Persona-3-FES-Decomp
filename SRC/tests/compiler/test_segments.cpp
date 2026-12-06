// Segment classification on small synthetic images (test bytes only, no game data).
#include "../support/test_framework.hpp"

#include "p3fes/analysis/segments.hpp"

#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace p3fes::analysis;

namespace {

constexpr std::uint32_t kBase = 0x00100000u;

void put(std::vector<std::uint8_t>& img, std::uint32_t addr, std::uint32_t w)
{
    for (int i = 0; i < 4; ++i) img[addr - kBase + i] = static_cast<std::uint8_t>(w >> (8 * i));
}

SegmentKind kindAt(const std::vector<Segment>& segs, std::uint32_t a)
{
    for (const auto& s : segs)
        if (a >= s.begin && a < s.end) return s.kind;
    return SegmentKind::Unknown;
}

} // namespace

TEST_CASE("segments: code, padding, jump table, bss and heuristic data kinds")
{
    std::vector<std::uint8_t> img(0x200, 0);
    Discovery d;
    d.functions.push_back({kBase, kBase + 0x10});
    d.functions.push_back({kBase + 0x20, kBase + 0x30});
    d.codeEnd = kBase + 0x30;
    d.jumpTables.push_back({kBase + 0x8, kBase + 0x40, 2});
    for (std::uint32_t a = kBase; a < kBase + 0x30; a += 4) put(img, a, 0x24020001u); // non-zero code words
    for (std::uint32_t a = kBase + 0x10; a < kBase + 0x20; a += 4) put(img, a, 0); // padding between the functions
    put(img, kBase + 0x40, kBase + 0x20);
    put(img, kBase + 0x44, kBase + 0x24);
    std::memcpy(&img[0x60], "Hello", 6);                       // string at 0x100060, padded to 0x68
    put(img, kBase + 0x70, kBase + 0x10);                     // pointer into the image
    put(img, kBase + 0x74, std::bit_cast<std::uint32_t>(1.5f)); // float
    put(img, kBase + 0x78, 0x12345677u);                       // nothing fits
    SegmentOptions o;
    o.bssBegin = kBase + 0x180;
    o.bssEnd = kBase + 0x200;

    const auto segs = classifySegments(img, kBase, d, o);
    CHECK(checkSegments(segs, d).empty());
    CHECK(kindAt(segs, kBase + 0x04) == SegmentKind::Code);
    CHECK(kindAt(segs, kBase + 0x10) == SegmentKind::Padding);
    CHECK(kindAt(segs, kBase + 0x40) == SegmentKind::JumpTable);
    CHECK(kindAt(segs, kBase + 0x60) == SegmentKind::String);
    CHECK(kindAt(segs, kBase + 0x66) == SegmentKind::String);
    CHECK(kindAt(segs, kBase + 0x70) == SegmentKind::Pointer);
    CHECK(kindAt(segs, kBase + 0x74) == SegmentKind::Float);
    CHECK(kindAt(segs, kBase + 0x78) == SegmentKind::Unknown);
    CHECK(kindAt(segs, kBase + 0x100) == SegmentKind::Zero);
    CHECK(kindAt(segs, kBase + 0x180) == SegmentKind::Bss);
    // Full coverage, sorted, no gaps.
    CHECK_EQ(segs.front().begin, kBase);
    CHECK_EQ(segs.back().end, kBase + 0x200u);
    for (std::size_t i = 1; i < segs.size(); ++i) CHECK_EQ(segs[i].begin, segs[i - 1].end);
}

TEST_CASE("segments: a jump table inside a function is reported")
{
    std::vector<std::uint8_t> img(0x40, 0);
    Discovery d;
    d.functions.push_back({kBase, kBase + 0x20});
    d.jumpTables.push_back({kBase + 0x4, kBase + 0x10, 2});
    const auto segs = classifySegments(img, kBase, d, {});
    CHECK(!checkSegments(segs, d).empty());
}
