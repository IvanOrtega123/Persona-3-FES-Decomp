// Native libsdr entry points against synthetic guest state.
#include "support/test_framework.hpp"

#include "p3fes/libsdr/libsdr.hpp"

using namespace p3fes;
using hle::HookOutcome;

namespace {

struct Rig {
    runtime::GuestMemory mem;
    ee::EEState s{};
    libsdr::Libsdr sdr;
    Rig() : sdr(libsdr::LibsdrConfig{0x00200000, 0x00200004, {}}) {}
    void args(std::initializer_list<std::uint32_t> a)
    {
        unsigned i = 0;
        for (const auto v : a) {
            s.r(i < 4 ? 4 + i : 8 + (i - 4)).setU64(0, v);
            ++i;
        }
    }
    std::uint32_t v0() const { return s.r(2).u32(0); }
    HookOutcome remote(std::initializer_list<std::uint32_t> a)
    {
        args(a);
        return sdr.remote(s, mem);
    }
};

bool returned(const HookOutcome& o) { return o.action == HookOutcome::Action::Return; }

} // namespace

TEST_CASE("libsdr: init clears the completion function, then libsd calls reach the state")
{
    Rig r;
    CHECK(!returned(r.remote({1, 0x8010, 0x0980, 0x3FFF}))); // before init
    r.mem.store32(0x00200000, 0x00123456);
    r.mem.store32(0x00200004, 0x00777777);
    CHECK(returned(r.sdr.remoteInit(r.s, r.mem)));
    CHECK_EQ(r.v0(), 0u);
    CHECK_EQ(r.mem.load32(0x00200000), 0u);
    CHECK_EQ(r.mem.load32(0x00200004), 0u);

    CHECK(returned(r.remote({1, 0x8010, 0x0980, 0x3FFF})));
    CHECK(returned(r.remote({1, 0x8020, 0x0980})));
    CHECK_EQ(r.v0(), 0x3FFFu);
    CHECK(!returned(r.remote({1, 0x8020, 0x0A80}))); // never set: refused, not invented
    CHECK(returned(r.remote({1, 0x8050, 0x1C00, 0x1FFFF0})));
    CHECK(returned(r.remote({1, 0x8060, 0x1C00})));
    CHECK_EQ(r.v0(), 0x1FFFF0u);
    CHECK(!returned(r.remote({0, 0x8010, 0x0980, 0}))); // no-wait calls are not replaced
    CHECK(!returned(r.remote({1, 0x80D0, 0, 0, 0, 0, 0}))); // voice transfer: not replaced yet
    CHECK_EQ(r.sdr.commandCounts().at(0x8010), 1u);
}

TEST_CASE("libsdr: interrupt handler commands return the previous handler")
{
    Rig r;
    r.sdr.remoteInit(r.s, r.mem);
    CHECK(returned(r.remote({1, 0x8160, 1, 0x00300000, 7})));
    CHECK_EQ(r.v0(), 0u);
    CHECK(returned(r.remote({1, 0x8160, 1, 0, 0})));
    CHECK_EQ(r.v0(), 0x00300000u);
    CHECK(returned(r.remote({1, 0x8170, 0x00310000})));
    CHECK(returned(r.remote({1, 0x8170, 0})));
    CHECK_EQ(r.v0(), 0x00310000u);
}

TEST_CASE("libsdr: user commands go to registered handlers or stop")
{
    Rig r;
    r.sdr.remoteInit(r.s, r.mem);
    CHECK(!returned(r.remote({1, 0x90F0, 0x00400000, 0x40})));
    std::uint32_t seenBuf = 0, seenSize = 0;
    r.sdr.setUserCommand(15, [&](ee::EEState&, runtime::GuestMemory&, std::uint32_t cmd, std::uint32_t buf,
                                 std::uint32_t size, std::uint32_t& result) {
        CHECK_EQ(cmd, 0x90F0u);
        seenBuf = buf;
        seenSize = size;
        result = 42;
        return HookOutcome::returned();
    });
    CHECK(returned(r.remote({1, 0x90F0, 0x00400000, 0x40})));
    CHECK_EQ(r.v0(), 42u);
    CHECK_EQ(seenBuf, 0x00400000u);
    CHECK_EQ(seenSize, 0x40u);
}

TEST_CASE("libsdr: callback thread init and quit follow the original's return values")
{
    Rig r;
    CHECK(!returned(r.sdr.callbackInit(r.s, r.mem))); // before init
    r.sdr.remoteInit(r.s, r.mem);
    r.args({0x20});
    CHECK(returned(r.sdr.callbackInit(r.s, r.mem)));
    CHECK_EQ(r.v0(), libsdr::Libsdr::kCallbackThreadStandIn);
    CHECK(returned(r.sdr.callbackInit(r.s, r.mem)));
    CHECK_EQ(r.v0(), 0xFFFFFFFFu);
    CHECK(returned(r.sdr.callbackQuit(r.s, r.mem)));
    CHECK_EQ(r.v0(), 0u);
    CHECK(returned(r.sdr.callbackQuit(r.s, r.mem)));
    CHECK_EQ(r.v0(), 0xFFFFFFFFu);
}
