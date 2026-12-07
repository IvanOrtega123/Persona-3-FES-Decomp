// Regression: a thread switch must not take the guest's time (retired instructions) from the
// next thread's saved context; time is CPU-global, like COP0.
#include "support/test_framework.hpp"

#include "p3fes/kernel/kernel.hpp"
#include "p3fes/runtime/guest_memory.hpp"

using namespace p3fes;

namespace {

void call(kernel::Kernel& k, ee::EEState& s, std::int32_t number, std::initializer_list<std::uint32_t> args)
{
    unsigned r = 4;
    for (const auto a : args) s.r(r++).setU64(0, a);
    s.r(3).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(number)));
    k.syscall(s);
}

} // namespace

TEST_CASE("kernel: a thread switch keeps the retired-instruction count")
{
    runtime::GuestMemory mem;
    kernel::Kernel k(mem, kernel::KernelConfig{});
    ee::EEState s;
    s.pc = 0x00100004;
    call(k, s, 0x3C, {0, 0x00180000, 0x10000, 0, 0}); // SetupThread: main thread, priority 0
    constexpr std::uint32_t param = 0x00200000;
    mem.store32(param + 4, 0x00110000); // entry
    mem.store32(param + 8, 0x00190000); // stack
    mem.store32(param + 12, 0x1000);
    mem.store32(param + 20, 1);         // priority 1
    call(k, s, 0x20, {param});          // CreateThread
    const auto id = s.r(2).u32(0);
    call(k, s, 0x22, {id, 0});          // StartThread: priority 1 does not preempt priority 0
    CHECK(s.pc != 0x00110000u);
    s.retired = 123456;
    call(k, s, 0x29, {1, 2});           // ChangeThreadPriority(main, 2): switches to the new thread
    CHECK_EQ(s.pc, 0x00110000u);
    CHECK_EQ(s.retired, 123456u);
}
