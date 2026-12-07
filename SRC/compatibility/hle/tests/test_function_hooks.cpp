// Function replacement by address (no game data).
#include "support/test_framework.hpp"

#include "p3fes/hle/function_hooks.hpp"

#include <stdexcept>

using namespace p3fes;

TEST_CASE("hle: a hooked entry runs the handler and returns to $ra")
{
    runtime::GuestMemory mem;
    hle::FunctionHooks hooks;
    hooks.add(0x00100000, "f", [](ee::EEState& s, runtime::GuestMemory&) {
        hle::setResult(s, hle::argument(s, 0) + hle::argument(s, 4));
        return hle::HookOutcome::returned();
    });
    ee::EEState s{};
    s.pc = 0x00100000;
    s.r(4).setU64(0, 5);   // a0
    s.r(8).setU64(0, 7);   // t0 = fifth argument
    s.r(31).setU64(0, 0x00200008);
    hle::HookOutcome out;
    const auto* h = hooks.run(s, mem, out);
    CHECK(h != nullptr);
    CHECK(out.action == hle::HookOutcome::Action::Return);
    CHECK_EQ(s.pc, 0x00200008u);
    CHECK_EQ(s.nextPc, 0x0020000Cu);
    CHECK_EQ(s.r(2).u32(0), 12u);
    CHECK_EQ(s.retired, 1u);
    CHECK_EQ(h->calls, 1u);
}

TEST_CASE("hle: results are sign-extended; delay slots and unknown PCs do not run hooks")
{
    runtime::GuestMemory mem;
    hle::FunctionHooks hooks;
    hooks.add(0x00100000, "f", [](ee::EEState& s, runtime::GuestMemory&) {
        hle::setResult(s, 0x81010013u);
        return hle::HookOutcome::returned();
    });
    ee::EEState s{};
    hle::HookOutcome out;
    s.pc = 0x00100004;
    CHECK(hooks.run(s, mem, out) == nullptr);
    s.pc = 0x00100000;
    s.inDelaySlot = 1;
    CHECK(hooks.run(s, mem, out) == nullptr);
    s.inDelaySlot = 0;
    CHECK(hooks.run(s, mem, out) != nullptr);
    CHECK_EQ(s.r(2).ud[0], 0xFFFFFFFF81010013ull);
}

TEST_CASE("hle: a stopping hook leaves the PC alone; bad bindings are refused")
{
    runtime::GuestMemory mem;
    hle::FunctionHooks hooks;
    hooks.add(0x00100000, "g", [](ee::EEState&, runtime::GuestMemory&) { return hle::HookOutcome::stop("why"); });
    ee::EEState s{};
    s.pc = 0x00100000;
    hle::HookOutcome out;
    hooks.run(s, mem, out);
    CHECK(out.action == hle::HookOutcome::Action::Stop);
    CHECK_EQ(out.detail, std::string("why"));
    CHECK_EQ(s.pc, 0x00100000u);
    bool threw = false;
    try { hooks.add(0x00100000, "again", [](ee::EEState&, runtime::GuestMemory&) { return hle::HookOutcome::returned(); }); }
    catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { hooks.add(0x00100002, "odd", [](ee::EEState&, runtime::GuestMemory&) { return hle::HookOutcome::returned(); }); }
    catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
}
