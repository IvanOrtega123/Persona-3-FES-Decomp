#include "support/test_framework.hpp"

#include "p3fes/kernel/syscall_names.hpp"

using p3fes::kernel::syscallName;

TEST_CASE("kernel: syscall names for numbers used by crt0")
{
    CHECK(syscallName(0x3C) == std::string_view("SetupThread"));
    CHECK(syscallName(0x3D) == std::string_view("SetupHeap"));
    CHECK(syscallName(0x23) == std::string_view("ExitThread"));
    CHECK(syscallName(0x64) == std::string_view("FlushCache"));
    CHECK(syscallName(-0x43) == std::string_view("iSignalSema"));
}

TEST_CASE("kernel: unknown numbers have no name")
{
    CHECK(!syscallName(0x3F).has_value());
    CHECK(!syscallName(0x1000).has_value());
    CHECK(p3fes::kernel::syscallNameCount() > 100u);
}
