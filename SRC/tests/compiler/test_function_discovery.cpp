// Function discovery on small synthetic R5900 images (test bytes only, no game data).
#include "../support/test_framework.hpp"

#include "p3fes/analysis/function_discovery.hpp"

#include <cstdint>
#include <stdexcept>
#include <vector>

using namespace p3fes::analysis;

namespace {

constexpr std::uint32_t kBase = 0x00100000u;

constexpr std::uint32_t R(std::uint32_t op, std::uint32_t rs, std::uint32_t rt, std::uint32_t rd, std::uint32_t sa,
                          std::uint32_t funct)
{
    return op << 26 | rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct;
}
constexpr std::uint32_t I(std::uint32_t op, std::uint32_t rs, std::uint32_t rt, std::uint32_t imm)
{
    return op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFFu);
}
constexpr std::uint32_t jal(std::uint32_t t) { return 0x0C000000u | ((t >> 2) & 0x03FFFFFFu); }
constexpr std::uint32_t j(std::uint32_t t) { return 0x08000000u | ((t >> 2) & 0x03FFFFFFu); }
constexpr std::uint32_t kNop = 0;
constexpr std::uint32_t kJrRa = 0x03E00008u;
constexpr std::uint32_t kUndefined = 0x4C000000u; // COP3: not an EE instruction

struct Image {
    std::vector<std::uint8_t> bytes;
    explicit Image(std::uint32_t size) : bytes(size, 0) {}
    void put(std::uint32_t addr, std::uint32_t w)
    {
        const std::uint32_t o = addr - kBase;
        if (o + 4 > bytes.size()) throw std::out_of_range("test image too small");
        for (int i = 0; i < 4; ++i) bytes[o + i] = static_cast<std::uint8_t>(w >> (8 * i));
    }
    void code(std::uint32_t addr, std::initializer_list<std::uint32_t> words)
    {
        for (const auto w : words) {
            put(addr, w);
            addr += 4;
        }
    }
};

const DiscoveredFunction* find(const Discovery& d, std::uint32_t start)
{
    for (const auto& f : d.functions) {
        if (f.start == start) return &f;
    }
    return nullptr;
}

// Registers: zero 0, at 1, v0 2, v1 3, a0 4.
Image layout()
{
    Image im(0x210);
    // entry: calls F1 and F4, builds the address of F6 with lui/addiu, returns.
    im.code(0x100000, {jal(0x100040), kNop, jal(0x1000C0), kNop, I(15, 0, 4, 0x10), I(9, 4, 4, 0x00A0), kJrRa, kNop});
    // F1: switch on a0 through a two-entry table at 0x100200 (the compiler's idiom).
    im.code(0x100040, {I(11, 4, 1, 2), I(4, 1, 0, (0x100070 - 0x100048) / 4), kNop, I(15, 0, 3, 0x10),
                       I(9, 3, 3, 0x0200), R(0, 0, 4, 2, 2, 0), R(0, 2, 3, 2, 0, 33), I(35, 2, 2, 0),
                       R(0, 2, 0, 0, 0, 8), kNop,
                       kJrRa, kNop,      // case 0 at 0x100068
                       kJrRa, kNop});    // case 1 / default at 0x100070
    // F2: referenced only by a data word at 0x100208.
    im.code(0x100080, {I(9, 0, 2, 1), kJrRa, kNop});
    // F3: referenced by nothing, right after F2.
    im.code(0x100090, {kJrRa, I(9, 0, 2, 2)});
    // F6: its address is built in the entry function.
    im.code(0x1000A0, {I(9, 0, 2, 3), kJrRa, kNop});
    // F5: reached only through F4's tail jump.
    im.code(0x1000B0, {kJrRa, kNop});
    // F4: tail call (backwards) to F5.
    im.code(0x1000C0, {j(0x1000B0), kNop});
    // Data: jump table, then a pointer to F2.
    im.code(0x100200, {0x100068, 0x100070, 0x100080});
    return im;
}

} // namespace

TEST_CASE("discovery: every kind of start evidence")
{
    const Image im = layout();
    DiscoveryOptions o;
    o.entry = kBase;
    const Discovery d = discoverFunctions(im.bytes, kBase, o);

    CHECK_EQ(d.functions.size(), std::size_t{7});
    struct Expect {
        std::uint32_t start, end;
        StartEvidence evidence;
    };
    const Expect expected[] = {
        {0x100000, 0x100020, StartEvidence::Entry},       {0x100040, 0x100078, StartEvidence::Call},
        {0x100080, 0x10008C, StartEvidence::DataPointer}, {0x100090, 0x100098, StartEvidence::Gap},
        {0x1000A0, 0x1000AC, StartEvidence::AddressConstant}, {0x1000B0, 0x1000B8, StartEvidence::TailJump},
        {0x1000C0, 0x1000C8, StartEvidence::Call},
    };
    for (const auto& e : expected) {
        const auto* f = find(d, e.start);
        CHECK(f != nullptr);
        CHECK_EQ(f->end, e.end);
        CHECK(f->evidence == e.evidence);
        CHECK(f->clean);
        CHECK(f->contiguous);
    }
    CHECK_EQ(find(d, 0x100040)->callSites, 1u);
    CHECK(find(d, 0x100040)->returns);
    CHECK(!find(d, 0x1000C0)->returns); // leaves through the tail jump
    CHECK_EQ(d.jumpTables.size(), std::size_t{1});
    CHECK_EQ(d.jumpTables[0].jumpAddress, 0x100060u);
    CHECK_EQ(d.jumpTables[0].tableAddress, 0x100200u);
    CHECK_EQ(d.jumpTables[0].entries, 2u);
    CHECK_EQ(d.codeEnd, 0x1000C8u);
}

TEST_CASE("discovery: weaker evidence can be switched off")
{
    const Image im = layout();
    DiscoveryOptions o;
    o.entry = kBase;
    o.useAddressConstants = false;
    o.useDataPointers = false;
    o.useGaps = false;
    const Discovery d = discoverFunctions(im.bytes, kBase, o);
    CHECK_EQ(d.functions.size(), std::size_t{4}); // entry, F1, F4, F5
    CHECK(find(d, 0x100080) == nullptr);
    CHECK(find(d, 0x1000A0) == nullptr);
}

TEST_CASE("discovery: undefined words are never accepted as code")
{
    Image im(0x50);
    im.code(0x100000, {jal(0x100040), kNop, kJrRa, kNop});
    im.code(0x100010, {kUndefined, kJrRa, kNop}); // looks like a function after one bad word
    im.code(0x100040, {kJrRa, kNop});
    DiscoveryOptions o;
    o.entry = kBase;
    const Discovery d = discoverFunctions(im.bytes, kBase, o);
    CHECK_EQ(d.functions.size(), std::size_t{2});
    CHECK(find(d, 0x100010) == nullptr);
    CHECK(find(d, 0x100014) == nullptr);
}

TEST_CASE("discovery: a call into undefined words is reported as unclean")
{
    Image im(0x50);
    im.code(0x100000, {jal(0x100040), kNop, kJrRa, kNop});
    im.code(0x100040, {kUndefined});
    DiscoveryOptions o;
    o.entry = kBase;
    const Discovery d = discoverFunctions(im.bytes, kBase, o);
    const auto* f = find(d, 0x100040);
    CHECK(f != nullptr);
    CHECK(!f->clean);
}

TEST_CASE("discovery: rejects an entry point outside the image")
{
    Image im(0x10);
    DiscoveryOptions o;
    o.entry = kBase + 0x100;
    CHECK_THROWS_AS(discoverFunctions(im.bytes, kBase, o), std::invalid_argument);
    o.entry = kBase + 2;
    CHECK_THROWS_AS(discoverFunctions(im.bytes, kBase, o), std::invalid_argument);
}
