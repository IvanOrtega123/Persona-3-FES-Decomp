#include "support/test_framework.hpp"

#include "p3fes/dma/channels.hpp"
#include "p3fes/dma/dmac.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <memory>
#include <vector>

using namespace p3fes;
using runtime::U128;

namespace {

struct Recorder : dma::ChannelSink {
    std::vector<U128> data;
    std::vector<std::uint64_t> tags;
    void receive(std::span<const U128> q) override { data.insert(data.end(), q.begin(), q.end()); }
    void receiveTag(std::uint64_t upper) override { tags.push_back(upper); }
};

std::uint64_t dmatag(std::uint32_t qwc, std::uint32_t id, std::uint32_t addr, bool irq = false)
{
    return qwc | (std::uint64_t{id} << 28) | (std::uint64_t{irq} << 31) | (std::uint64_t{addr} << 32);
}

struct Rig {
    runtime::GuestMemory mem;
    std::shared_ptr<dma::Dmac> dmac = std::make_shared<dma::Dmac>();
    Recorder sink;
    std::shared_ptr<dma::DmaChannel> ch;
    explicit Rig(unsigned channel)
    {
        ch = std::make_shared<dma::DmaChannel>(channel, mem, *dmac, &sink);
        mem.mapMmio(dma::kChannelBase[channel], dma::kChannelRegionSize, ch);
    }
    void put(std::uint32_t addr, std::uint64_t lo, std::uint64_t hi = 0) { mem.store128(addr, {lo, hi}); }
};

} // namespace

TEST_CASE("dma channel: normal mode moves QWC quadwords, clears STR, sets D_STAT")
{
    Rig r(dma::ChGif);
    r.put(0x1000, 1, 2);
    r.put(0x1010, 3, 4);
    const std::uint32_t base = 0xB000A000u;
    r.mem.store32(base + 0x10, 0x1000);
    r.mem.store32(base + 0x20, 2);
    r.mem.store32(base + 0x00, 0x101); // DIR = from memory, normal, STR
    CHECK_EQ(r.sink.data.size(), 2u);
    CHECK_EQ(r.sink.data[1].hi, 4u);
    CHECK_EQ(r.mem.load32(base + 0x00) & 0x100u, 0u);
    CHECK_EQ(r.mem.load32(base + 0x10), 0x1020u);
    CHECK_EQ(r.mem.load32(base + 0x20), 0u);
    CHECK_EQ(r.dmac->stat() & (1u << dma::ChGif), 1u << dma::ChGif);
}

TEST_CASE("dma channel: source chain follows cnt, next, ref, call, ret and end tags")
{
    Rig r(dma::ChVif1);
    // 0x2000 cnt(1) data; next tag at 0x2020: call(1) -> 0x3000, return to 0x2040.
    r.put(0x2000, dmatag(1, 1, 0), 0xAAAA);
    r.put(0x2010, 0x11);
    r.put(0x2020, dmatag(1, 5, 0x3000));
    r.put(0x2030, 0x22);
    r.put(0x2040, dmatag(1, 3, 0x5000)); // ref: data elsewhere, next tag follows
    r.put(0x2050, dmatag(1, 7, 0));      // end
    r.put(0x2060, 0x55);
    r.put(0x3000, dmatag(1, 2, 0x4000)); // next -> 0x4000
    r.put(0x3010, 0x33);
    r.put(0x4000, dmatag(1, 6, 0));      // ret -> 0x2040
    r.put(0x4010, 0x44);
    r.put(0x5000, 0x99);
    const std::uint32_t base = 0xB0009000u;
    r.mem.store32(base + 0x30, 0x2000);
    r.mem.store32(base + 0x20, 0);
    r.mem.store32(base + 0x00, 0x145); // TTE, chain, from memory, STR
    std::vector<std::uint64_t> got;
    for (const auto& q : r.sink.data) got.push_back(q.lo);
    CHECK(got == (std::vector<std::uint64_t>{0x11, 0x22, 0x33, 0x44, 0x99, 0x55}));
    CHECK_EQ(r.sink.tags.size(), 6u);
    CHECK_EQ(r.sink.tags[0], 0xAAAAu);
    CHECK_EQ((r.ch->regs().chcr >> 4) & 3u, 0u); // ASP back to 0
    CHECK_EQ(r.ch->regs().chcr >> 28, 7u);       // TAG holds the last tag's upper 16 bits
    CHECK(!r.ch->unsupported().has_value());
}

TEST_CASE("dma channel: an IRQ tag with TIE stops the chain; scratchpad channels")
{
    Rig r(dma::ChGif);
    r.put(0x2000, dmatag(1, 1, 0, true));
    r.put(0x2010, 0x11);
    r.put(0x2020, dmatag(0, 7, 0));
    r.mem.store32(0xB000A030u, 0x2000);
    r.mem.store32(0xB000A000u, 0x185); // TIE, chain, STR
    CHECK_EQ(r.sink.data.size(), 1u);
    CHECK_EQ(r.ch->regs().tadr, 0x2020u);

    Rig to(dma::ChToSpr);
    to.put(0x6000, 0x1234, 0x5678);
    to.mem.store32(0xB000D410u, 0x6000);
    to.mem.store32(0xB000D420u, 1);
    to.mem.store32(0xB000D480u, 0x100);
    to.mem.store32(0xB000D400u, 0x100);
    CHECK_EQ(to.mem.load64(0x70000100u), 0x1234u);
    CHECK_EQ(to.mem.load32(0xB000D480u), 0x110u);

    Rig from(dma::ChFromSpr);
    from.mem.store64(0x70000200u, 0xCAFE);
    from.mem.store32(0xB000D010u, 0x7000);
    from.mem.store32(0xB000D020u, 1);
    from.mem.store32(0xB000D080u, 0x200);
    from.mem.store32(0xB000D000u, 0x100);
    CHECK_EQ(from.mem.load64(0x7000), 0xCAFEu);
    CHECK_EQ(from.dmac->stat() & (1u << dma::ChFromSpr), 1u << dma::ChFromSpr);
}
