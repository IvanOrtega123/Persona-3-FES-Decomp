// Syscall census on small synthetic images (test bytes only, no game data).
#include "../support/test_framework.hpp"

#include "p3fes/analysis/syscall_census.hpp"

#include <cstdint>
#include <initializer_list>
#include <vector>

using namespace p3fes::analysis;

namespace {

constexpr std::uint32_t kBase = 0x00200000u;
constexpr std::uint32_t kSyscall = 0x0000000Cu;
constexpr std::uint32_t kNop = 0;
constexpr std::uint32_t kJrRa = 0x03E00008u;

constexpr std::uint32_t I(std::uint32_t op, std::uint32_t rs, std::uint32_t rt, std::uint32_t imm)
{
    return op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFFu);
}
constexpr std::uint32_t addiuV1(std::int32_t v) { return I(0x09, 0, 3, static_cast<std::uint32_t>(v)); }

std::vector<std::uint8_t> image(std::initializer_list<std::uint32_t> words)
{
    std::vector<std::uint8_t> out;
    for (auto w : words)
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(w >> (8 * i)));
    return out;
}

} // namespace

TEST_CASE("census: libkernel wrapper resolves the number")
{
    const auto img = image({addiuV1(0x3C), kSyscall, kJrRa, kNop});
    const auto sites = findSyscallSites(img, kBase, {});
    CHECK_EQ(sites.size(), 1u);
    CHECK_EQ(sites[0].address, kBase + 4);
    CHECK(sites[0].number.has_value());
    CHECK_EQ(*sites[0].number, 0x3C);
    CHECK_EQ(sites[0].numberSetAt, kBase);
}

TEST_CASE("census: negative interrupt-context numbers are sign-extended")
{
    const auto img = image({addiuV1(-0x43), kNop, kSyscall});
    const auto sites = findSyscallSites(img, kBase, {});
    CHECK_EQ(sites.size(), 1u);
    CHECK_EQ(*sites[0].number, -0x43);
}

TEST_CASE("census: ori form resolves")
{
    const auto img = image({I(0x0D, 0, 3, 0x64), kSyscall});
    CHECK_EQ(*findSyscallSites(img, kBase, {})[0].number, 0x64);
}

TEST_CASE("census: v1 from a register or a load is unresolved")
{
    // lw v1, 0(a0); syscall
    const auto img = image({addiuV1(5), I(0x23, 4, 3, 0), kSyscall});
    const auto sites = findSyscallSites(img, kBase, {});
    CHECK_EQ(sites.size(), 1u);
    CHECK(!sites[0].number.has_value());
}

TEST_CASE("census: scan stops at a branch")
{
    // addiu v1, zero, 7; beq zero, zero, +; nop; syscall
    const auto img = image({addiuV1(7), I(0x04, 0, 0, 1), kNop, kSyscall});
    CHECK(!findSyscallSites(img, kBase, {})[0].number.has_value());
}

TEST_CASE("census: code range limits the scan")
{
    const auto img = image({addiuV1(1), kSyscall, addiuV1(2), kSyscall});
    SyscallCensusOptions o;
    o.codeBegin = kBase + 8;
    const auto sites = findSyscallSites(img, kBase, o);
    CHECK_EQ(sites.size(), 1u);
    CHECK_EQ(*sites[0].number, 2);
}
