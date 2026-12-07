#include "support/test_framework.hpp"

#include "p3fes/graphics/gs_privileged.hpp"

using namespace p3fes;

namespace {

runtime::MmioAccess at(std::uint32_t paddr, std::uint8_t size = 8)
{
    return {paddr, paddr, size};
}

} // namespace

TEST_CASE("gs: CSR FIELD alternates per VBLANK only in interlaced mode")
{
    kernel::Intc intc;
    graphics::GsPrivileged gs(intc);
    CHECK_EQ(gs.read(at(graphics::kGsCsr)).lo & graphics::csr::Field, 0u);
    gs.vblankStart(); // progressive (SMODE2.INT = 0): FIELD stays
    CHECK_EQ(gs.read(at(graphics::kGsCsr)).lo & graphics::csr::Field, 0u);
    gs.write(at(graphics::kGsPrivBase + 0x20), {1, 0}); // SMODE2.INT = 1
    CHECK_EQ(gs.display(2), 1u);
    CHECK_EQ(gs.read(at(graphics::kGsPrivBase + 0x20)).lo, 0u); // display registers are write-only
    gs.vblankStart();
    CHECK_EQ(gs.read(at(graphics::kGsCsr)).lo & graphics::csr::Field, graphics::csr::Field);
    gs.vblankStart();
    CHECK_EQ(gs.read(at(graphics::kGsCsr)).lo & graphics::csr::Field, 0u);
    // A 32-bit read of the upper word sees bits 63:32 (here 0), the low word the flags.
    CHECK_EQ(gs.read(at(graphics::kGsCsr + 4, 4)).lo, 0u);
    CHECK((gs.read(at(graphics::kGsCsr, 4)).lo & graphics::csr::FifoEmpty) != 0);
}

TEST_CASE("gs: VSINT is a write-1-to-clear event that interrupts only when IMR unmasks it")
{
    kernel::Intc intc;
    intc.toggleMask(1u << kernel::IntcGs);
    graphics::GsPrivileged gs(intc);
    gs.setImr(0xFF00); // everything masked
    gs.vblankStart();
    CHECK((gs.csr() & graphics::csr::VsInt) != 0);
    CHECK_EQ(intc.pending(), 0u);
    gs.write(at(graphics::kGsCsr), {graphics::csr::VsInt, 0});
    CHECK_EQ(gs.csr() & graphics::csr::VsInt, 0u);

    gs.write(at(graphics::kGsImr), {0x7700, 0}); // VSMSK (bit 11) clear
    CHECK_EQ(gs.imr(), 0x7700u);
    gs.vblankStart();
    CHECK_EQ(intc.pending(), 1u << kernel::IntcGs);
    intc.acknowledge(kernel::IntcGs);
    gs.vblankStart(); // still set (not cleared by the guest): no new edge
    CHECK_EQ(intc.pending(), 0u);
    gs.write(at(graphics::kGsCsr), {graphics::csr::Reset, 0});
    CHECK_EQ(gs.csr() & graphics::csr::Events, 0u);
}
