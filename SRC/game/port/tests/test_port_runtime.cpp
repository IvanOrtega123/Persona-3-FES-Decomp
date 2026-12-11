// Runtime of the converted game code (game/port, docs/native-game-code.md "Converter design"):
// guest pointers, guest data, calls into guest code (with host objects copied to the guest stack)
// and the adapter that enters a converted function from guest code. Hand-assembled guest code on
// the reference interpreter; no game data needed.
#include <bit>
#include "support/test_framework.hpp"

#include "p3fes/game/port/p3g.hpp"
#include "p3fes/interp/interpreter.hpp"

#include <cstring>
#include <string>

using namespace p3fes;

namespace {

constexpr std::uint32_t kJrRa = 0x03E00008;
constexpr std::uint32_t kNop = 0;

std::string runToReturn(ee::EEState& s, runtime::GuestMemory& m, std::uint32_t ret)
{
    interp::Interpreter in(s, m);
    for (int i = 0; i < 100000; ++i) {
        if (s.pc == ret && s.inDelaySlot == 0) return {};
        const auto r = in.step();
        if (!r.ok()) return std::string("stopped: ") + r.detail;
    }
    return "instruction limit";
}

void put(runtime::GuestMemory& m, std::uint32_t at, std::initializer_list<std::uint32_t> words)
{
    for (const auto w : words) {
        m.store32(at, w);
        at += 4;
    }
}

struct Fixture {
    ee::EEState cpu{};
    runtime::GuestMemory mem;
    hle::Guest guest{cpu, mem, [this](ee::EEState& s, std::uint32_t ret) { return runToReturn(s, mem, ret); }};
    Fixture() { cpu.r(29).setU64(0, 0x01F00000); }
};

// Upstream USA addresses -> test addresses.
struct TestResolver final : p3g::Resolver {
    std::uint32_t function(std::uint32_t usa) const override { return usa == 0x00111110 ? 0x00200000 : 0; }
    std::uint32_t data(std::uint32_t usa) const override { return usa == 0x00777770 ? 0x00300000 : 0; }
    std::uint32_t string(std::uint32_t fn, const char* text) const override
    {
        return fn == 0x00111110 && std::strcmp(text, "rootProc") == 0 ? 0x00310000 : 0;
    }
};

struct Node {
    std::int32_t value;
    p3g::gptr<Node> next;
    p3g::gfn<std::int32_t(std::int32_t)> fn;
};
static_assert(sizeof(Node) == 12);

} // namespace

TEST_CASE("guest pointers are 4-byte guest addresses that read guest memory")
{
    Fixture f;
    p3g::GuestScope scope(f.guest);
    auto* a = reinterpret_cast<Node*>(p3g::hostOf(0x00100000));
    auto* b = reinterpret_cast<Node*>(p3g::hostOf(0x00100010));
    a->value = 7;
    a->next = b; // stored as the guest address
    b->value = 9;
    b->next = nullptr;
    CHECK_EQ(f.mem.load32(0x00100004), 0x00100010u);
    CHECK_EQ(a->next->value, 9);
    CHECK(b->next == nullptr);
    // Mirrors of RDRAM and the scratchpad map to the same bytes.
    CHECK(p3g::hostOf(0x20100000) == reinterpret_cast<std::uint8_t*>(a));
    CHECK(p3g::hostOf(0x80100000) == reinterpret_cast<std::uint8_t*>(a));
    f.mem.store32(0x70000010, 0x12345678);
    CHECK_EQ(*reinterpret_cast<std::uint32_t*>(p3g::hostOf(0x70000010)), 0x12345678u);
    CHECK_EQ(p3g::guestOf(p3g::hostOf(0x70000010)), 0x70000010u);
    // Numbers smuggled through pointer types come back unchanged.
    CHECK_EQ(p3g::guestOf(reinterpret_cast<void*>(std::uintptr_t{0xFFFFFFFF})), 0xFFFFFFFFu);
    CHECK_EQ(p3g::guestOf(reinterpret_cast<void*>(std::uintptr_t{0x44})), 0x44u);
    // A host object cannot be stored in guest memory.
    int local = 0;
    bool threw = false;
    try {
        a->next = reinterpret_cast<Node*>(&local);
    } catch (const hle::GuestCallFailed&) {
        threw = true;
    }
    CHECK(threw);
    // Pointer arithmetic steps by the pointee size.
    p3g::gptr<Node> p = a;
    ++p;
    CHECK_EQ(p.addr, 0x0010000Cu);
}

TEST_CASE("guest data and string literals resolve through the executable's resolver")
{
    Fixture f;
    TestResolver r;
    p3g::setResolver(&r);
    p3g::GuestScope scope(f.guest);
    f.mem.store32(0x00300000, 41);
    auto& counter = p3g::data<std::int32_t, 0x00777770>("counter");
    ++counter;
    CHECK_EQ(f.mem.load32(0x00300000), 42u);
    std::memcpy(p3g::hostOf(0x00310000), "rootProc", 9);
    CHECK_EQ(p3g::guestOf(p3g::lit(0x00111110, "rootProc")), 0x00310000u);
    // A literal the executable has no copy of stays the C++ text.
    const char* other = "other";
    CHECK(p3g::lit(0x00111110, other) == other);
    p3g::setResolver(nullptr);
}

TEST_CASE("calls into guest code pass integers, guest pointers and copies of host objects")
{
    Fixture f;
    TestResolver r;
    p3g::setResolver(&r);
    p3g::GuestScope scope(f.guest);
    // int f(int* p, int add): *p += add; return *p   (lw v0,0(a0); addu v0,v0,a1; jr ra; sw v0,0(a0))
    put(f.mem, 0x00200000, {0x8C820000, 0x00451021, kJrRa, 0xAC820000});
    const std::uint32_t fn = p3g::fnAddress<0x00111110>("add");
    CHECK_EQ(fn, 0x00200000u);

    // A guest pointer goes as its address.
    auto* g = reinterpret_cast<std::int32_t*>(p3g::hostOf(0x00100100));
    *g = 5;
    CHECK_EQ(p3g::callGuest<std::int32_t>(fn, "add", g, 3), 8);
    CHECK_EQ(*g, 8);

    // A host local is copied below the stack pointer and copied back after the call.
    std::int32_t local = 100;
    CHECK_EQ(p3g::callGuest<std::int32_t>(fn, "add", &local, -1), 99);
    CHECK_EQ(local, 99);
    CHECK_EQ(f.cpu.r(29).u32(0), 0x01F00000u); // stack pointer put back

    // Through a function pointer held in guest memory.
    auto* node = reinterpret_cast<Node*>(p3g::hostOf(0x00100200));
    node->fn = p3g::FnRef{0x00111110, "add"};
    CHECK_EQ(node->fn.addr, 0x00200000u);
    p3g::setResolver(nullptr);
}

namespace {
std::int32_t converted(Node* n, std::int32_t k) { return n->value * k; }
} // namespace

TEST_CASE("the adapter enters a converted function with the guest's arguments")
{
    Fixture f;
    auto* n = reinterpret_cast<Node*>(f.mem.hostPointer(0x00100300, sizeof(Node)));
    n->value = 6;
    f.cpu.r(4).setU64(0, 0x00100300);
    f.cpu.r(5).setU64(0, static_cast<std::uint64_t>(std::int64_t{-7}));
    {
        p3g::GuestScope scope(f.guest);
        p3g::Adapter a{f.guest};
        auto x0 = a.arg<Node*>();
        auto x1 = a.arg<std::int32_t>();
        a.ret(converted(x0, x1));
    }
    CHECK_EQ(static_cast<std::int64_t>(f.cpu.r(2).u64(0)), -42);
}

TEST_CASE("integer and pointer casts keep guest values")
{
    Fixture f;
    p3g::GuestScope scope(f.guest);
    // (void*)0x717fb passed back to guest code is the number again.
    void* p = p3g::toPtr<void*>(0x717FB);
    CHECK_EQ(p3g::guestOf(p), 0x000717FBu);
    CHECK(p3g::toPtr<void*>(0) == nullptr);
    // (u32)pointer is the guest address, for host pointers into guest memory and guest pointers.
    auto* q = reinterpret_cast<std::int32_t*>(p3g::hostOf(0x00100400));
    CHECK_EQ(p3g::toInt<std::uint32_t>(q), 0x00100400u);
    p3g::gptr<std::int32_t> g = q;
    CHECK_EQ(p3g::toInt<std::uint32_t>(g), 0x00100400u);
    CHECK_EQ(p3g::toInt<std::uint32_t>(p3g::toPtr<void*>(0xFFFFFFFFu)), 0xFFFFFFFFu);
}

static float addOpaque(volatile float a, volatile float b) { return a + b; }
static float mulOpaque(volatile float a, volatile float b) { return a * b; }

TEST_CASE("converted code computes floats as the EE FPU rounds them")
{
    Fixture f;
    const float tiny = std::bit_cast<float>(0x33C00000u); // 1.5 * 2^-24: nearest rounds 1 + it up
    CHECK_EQ(std::bit_cast<std::uint32_t>(addOpaque(1.0f, tiny)), 0x3F800001u); // host mode
    {
        p3g::GuestScope scope(f.guest);
        CHECK_EQ(std::bit_cast<std::uint32_t>(addOpaque(1.0f, tiny)), 0x3F800000u); // toward zero
        // A denormal result is zero; a denormal operand reads as zero.
        CHECK_EQ(std::bit_cast<std::uint32_t>(mulOpaque(std::bit_cast<float>(0x00800000u), 0.5f)), 0u);
        CHECK_EQ(std::bit_cast<std::uint32_t>(addOpaque(std::bit_cast<float>(0x00000001u), 0.0f)), 0u);
    }
    CHECK_EQ(std::bit_cast<std::uint32_t>(addOpaque(1.0f, tiny)), 0x3F800001u); // put back
}

TEST_CASE("locals other code reaches live on the guest stack")
{
    Fixture f;
    p3g::GuestScope scope(f.guest);
    {
        p3g::StackLocal<char[0x100]> path;
        // Below the caller's $sp, 16-aligned, and a guest address (no host copy to guess a size for).
        CHECK_EQ(p3g::guestOf(&(*path)[0]), 0x01EFFF00u);
        CHECK_EQ(f.cpu.r(29).u32(0), 0x01EFFF00u);
        {
            p3g::StackLocal<std::int32_t[3]> inner;
            CHECK_EQ(p3g::guestOf(&(*inner)[0]), 0x01EFFEF0u);
        }
        CHECK_EQ(f.cpu.r(29).u32(0), 0x01EFFF00u);
    }
    CHECK_EQ(f.cpu.r(29).u32(0), 0x01F00000u); // put back
}

TEST_CASE("locals take the original's frame offsets, from the top down")
{
    Fixture f;
    TestResolver r;
    p3g::setResolver(&r);
    const std::uint32_t addiu = 0x27BDFF70u; // addiu $sp, $sp, -0x90 at the function's entry
    std::memcpy(f.mem.hostPointer(0x00200000, 4), &addiu, 4);
    {
        p3g::GuestScope scope(f.guest);
        {
            // Called from converted code: the frame is reserved here.
            p3g::Frame frame(0x00111110, "rootProc");
            CHECK_EQ(f.cpu.r(29).u32(0), 0x01F00000u - 0x90u);
            p3g::StackLocal<std::uint8_t[0x40]> matrix; // mdl00317730 keeps its matrix at sp+0x50
            CHECK_EQ(p3g::guestOf(&(*matrix)[0]), 0x01F00000u - 0x40u);
            p3g::StackLocal<std::uint32_t[3]> next;
            CHECK_EQ(p3g::guestOf(&(*next)[0]), 0x01F00000u - 0x40u - 12u);
        }
        CHECK_EQ(f.cpu.r(29).u32(0), 0x01F00000u);
        {
            // Entered from guest code: the binding reserved it already.
            f.cpu.r(29).setU64(0, 0x01F00000u - 0x90u);
            p3g::noteReservedFrame(0x00200000, 0x01F00000u);
            p3g::Frame frame(0x00111110, "rootProc");
            CHECK_EQ(f.cpu.r(29).u32(0), 0x01F00000u - 0x90u);
            p3g::StackLocal<std::uint8_t[0x40]> matrix;
            CHECK_EQ(p3g::guestOf(&(*matrix)[0]), 0x01F00000u - 0x40u);
        }
        CHECK_EQ(f.cpu.r(29).u32(0), 0x01F00000u - 0x90u);
    }
    p3g::setResolver(nullptr);
}
