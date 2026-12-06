#include "support/test_framework.hpp"

#include "p3fes/dma/dmac.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <memory>

using namespace p3fes;

TEST_CASE("dmac: D_STAT status is write-1-clear, mask is write-1-toggle")
{
    runtime::GuestMemory mem;
    auto d = std::make_shared<dma::Dmac>();
    mem.mapMmio(dma::kDmacBase, dma::kDmacRegionSize, d);
    d->complete(dma::ChSif0);
    CHECK_EQ(mem.load32(0xB000E010u), 1u << 5);
    CHECK_EQ(d->pending(), 0u);                    // masked
    mem.store32(0xB000E010u, 1u << (16 + 5));       // toggle mask on
    CHECK_EQ(d->pending(), 1u << 5);
    mem.store32(0xB000E010u, 1u << (16 + 5));       // toggle mask off
    CHECK(!d->maskEnabled(dma::ChSif0));
    mem.store32(0xB000E010u, 1u << 5);              // clear status
    CHECK_EQ(d->stat(), 0u);
}

TEST_CASE("dmac: CPCOND0 follows D_PCR selected channels")
{
    dma::Dmac d;
    runtime::MmioAccess a{dma::kDPcr, dma::kDPcr, 4};
    d.write(a, {1u << 6, 0});
    CHECK(!d.cpcond0());
    d.complete(dma::ChSif1);
    CHECK(d.cpcond0());
}
