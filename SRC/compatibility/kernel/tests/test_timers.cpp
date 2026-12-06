#include "support/test_framework.hpp"

#include "p3fes/kernel/intc.hpp"
#include "p3fes/kernel/timers.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <memory>

using namespace p3fes;

namespace {

struct Rig {
    std::uint64_t now = 0;
    runtime::GuestMemory mem;
    std::shared_ptr<kernel::Intc> intc = std::make_shared<kernel::Intc>();
    std::shared_ptr<kernel::Timers> timers = std::make_shared<kernel::Timers>(*intc, [this] { return now; });
    Rig()
    {
        mem.mapMmio(kernel::kIntcStat, kernel::kIntcRegionSize, intc);
        mem.mapMmio(kernel::kTimerBase, kernel::kTimerRegionSize, timers);
    }
};

constexpr std::uint32_t T0_COUNT = 0xB0000000u, T0_MODE = 0xB0000010u, T0_COMP = 0xB0000020u;
constexpr std::uint32_t T2_COUNT = 0xB0001000u, T2_MODE = 0xB0001010u, T2_COMP = 0xB0001020u;
constexpr std::uint32_t T3_COUNT = 0xB0001800u, T3_MODE = 0xB0001810u;

} // namespace

TEST_CASE("timers: count runs at BUSCLK (EE / 2) only while CUE is set")
{
    Rig r;
    r.now = 1000;
    CHECK_EQ(r.mem.load32(T0_COUNT), 0u);
    r.mem.store32(T0_MODE, 0x80); // CUE, BUSCLK
    r.now = 1100;
    CHECK_EQ(r.mem.load32(T0_COUNT), 50u);
    r.mem.store32(T0_MODE, 0x00); // stop: the count is kept
    r.now = 5000;
    CHECK_EQ(r.mem.load32(T0_COUNT), 50u);
    r.mem.store32(T0_COUNT, 7);
    CHECK_EQ(r.mem.load32(T0_COUNT), 7u);
}

TEST_CASE("timers: prescalers and H-BLANK clock")
{
    Rig r;
    r.mem.store32(T2_MODE, 0x81); // BUSCLK / 16 = EE / 32
    r.mem.store32(T3_MODE, 0x83); // H-BLANK
    r.now = 32 * 10 + 31;
    CHECK_EQ(r.mem.load32(T2_COUNT), 10u);
    r.now = kernel::kEeCyclesPerHblank * 3;
    CHECK_EQ(r.mem.load32(T3_COUNT), 3u);
}

TEST_CASE("timers: compare sets EQUF and raises the interrupt once until cleared")
{
    Rig r;
    r.mem.store32(T2_COMP, 100);
    r.mem.store32(T2_MODE, 0x80 | 0x100); // CUE | CMPE
    r.now = 199;
    r.timers->advance(r.now);
    CHECK_EQ(r.intc->stat() & (1u << kernel::IntcTimer2), 0u);
    CHECK_EQ(r.timers->nextInterrupt(r.now).value(), 200u);
    r.now = 200;
    r.timers->advance(r.now);
    CHECK_EQ(r.intc->stat() & (1u << kernel::IntcTimer2), 1u << kernel::IntcTimer2);
    CHECK((r.mem.load32(T2_MODE) & 0x400u) != 0);
    r.intc->acknowledge(kernel::IntcTimer2);
    r.now = 200 + 2 * 0x10000;            // wraps and matches again, but EQUF is still set
    r.timers->advance(r.now);
    CHECK_EQ(r.intc->stat(), 0u);
    CHECK(!r.timers->nextInterrupt(r.now).has_value());
    r.mem.store32(T2_MODE, 0x80 | 0x100 | 0x400); // write 1 to EQUF: clear it
    CHECK_EQ(r.mem.load32(T2_MODE) & 0x400u, 0u);
}

TEST_CASE("timers: ZRET wraps at COMP; overflow sets OVFF")
{
    Rig r;
    r.mem.store32(T0_COMP, 10);
    r.mem.store32(T0_MODE, 0x80 | 0x40 | 0x100); // CUE | ZRET | CMPE
    r.now = 2 * 25;
    CHECK_EQ(r.mem.load32(T0_COUNT), 5u);
    CHECK_EQ(r.intc->stat() & (1u << kernel::IntcTimer0), 1u << kernel::IntcTimer0);

    Rig o;
    o.mem.store32(T2_COUNT, 0xFFF0);
    o.mem.store32(T2_MODE, 0x80 | 0x200); // CUE | OVFE
    o.now = 2 * 0x10;
    o.timers->advance(o.now);
    CHECK_EQ(o.mem.load32(T2_COUNT), 0u);
    CHECK((o.mem.load32(T2_MODE) & 0x800u) != 0);
    CHECK_EQ(o.intc->stat() & (1u << kernel::IntcTimer2), 1u << kernel::IntcTimer2);
}

TEST_CASE("timers: gate mode is reported as unsupported, not faked")
{
    Rig r;
    r.mem.store32(T0_MODE, 0x80 | 0x4);
    CHECK(r.timers->unsupported().has_value());
}
