#include "support/test_framework.hpp"

#include "p3fes/dma/dmac.hpp"
#include "p3fes/iop/pad.hpp"
#include "p3fes/iop/servers.hpp"
#include "p3fes/iop/sif.hpp"
#include "p3fes/iop/virtual_disc.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <filesystem>
#include <fstream>
#include <memory>

using namespace p3fes;

TEST_CASE("iop: disc paths map to the extracted disc tree")
{
    CHECK_EQ(*iop::VirtualDisc::discRelativePath("cdrom0:\\LIB31\\padman.irx;1"), std::string("LIB31/PADMAN.IRX"));
    CHECK_EQ(*iop::VirtualDisc::discRelativePath("cdrom:\\SYSTEM.CNF"), std::string("SYSTEM.CNF"));
    CHECK(!iop::VirtualDisc::discRelativePath("rom0:SIO2MAN").has_value());
    CHECK(!iop::VirtualDisc::discRelativePath("host0:file").has_value());
    CHECK(!iop::VirtualDisc::discRelativePath("cdrom0:\\..\\secret").has_value());
    CHECK(!iop::VirtualDisc::discRelativePath("cdrom0:\\").has_value());
}

TEST_CASE("iop: virtual disc reads files case-insensitively and never outside its root")
{
    const auto root = std::filesystem::temp_directory_path() / "p3fes_iop_disc_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "LIB31");
    {
        std::ofstream f(root / "LIB31" / "PADMAN.IRX", std::ios::binary);
        f << "IRX!";
    }
    iop::VirtualDisc disc(root);
    const auto d = disc.read("cdrom0:\\lib31\\PadMan.Irx;1");
    CHECK(d.has_value());
    CHECK_EQ(d->size(), 4u);
    CHECK(!disc.read("cdrom0:\\LIB31\\MISSING.IRX;1").has_value());
    CHECK(!disc.read("cdrom0:\\LIB31").has_value()); // a directory is not a file
    CHECK(!iop::VirtualDisc().read("cdrom0:\\LIB31\\PADMAN.IRX;1").has_value());
    std::filesystem::remove_all(root);
}

TEST_CASE("iop: heap allocates aligned first-fit blocks and reuses freed space")
{
    iop::IopHeap h(0x1000, 0x2000);
    const auto a = h.allocate(1);
    const auto b = h.allocate(0x20);
    CHECK_EQ(a, 0x1000u);
    CHECK_EQ(b, 0x1010u);
    CHECK(h.release(a));
    CHECK(!h.release(a));
    CHECK_EQ(h.allocate(0x10), 0x1000u);
    CHECK_EQ(h.allocate(0x2000), 0u); // larger than the heap
    CHECK_EQ(h.allocate(0), 0u);
    CHECK_EQ(h.used(), 0x30u);
}

namespace {

void put(runtime::GuestMemory& m, std::uint32_t a, std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> words)
{
    for (const auto& [off, v] : words) m.store32(a + off, v);
}

// One sceSifSetDma transfer descriptor at `desc`: {src, dst, size, attr}.
void sifDma(iop::Sif& sif, runtime::GuestMemory& m, std::uint32_t src, std::uint32_t dst, std::uint32_t size)
{
    put(m, 0x3000, {{0, src}, {4, dst}, {8, size}, {12, 0}});
    sif.setDma(0x3000, 1);
}

} // namespace

TEST_CASE("iop: SIF INIT, BIND and CALL reach the iopheap server and reply through SIF0")
{
    runtime::GuestMemory mem;
    dma::Dmac dmac;
    iop::Sif sif(mem, dmac);
    iop::VirtualDisc disc;
    iop::IopHeap heap(0x80000, 0x100000);
    sif.registerServer(iop::kServerIopHeap, std::make_shared<iop::IopHeapServer>(heap, sif.iopRam(), disc));

    // INIT (optional 0): announce the EE receive buffer.
    put(mem, 0x1000, {{0, 0x14}, {8, iop::kCmdInit}, {12, 0}, {16, 0x2000}});
    sifDma(sif, mem, 0x1000, iop::kIopCmdBuffer, 0x14);

    // BIND to iopheap.
    put(mem, 0x1100, {{0, 0x24}, {8, iop::kCmdRpcBind}, {0x10, 7}, {0x1C, 0x6000}, {0x20, iop::kServerIopHeap}});
    sifDma(sif, mem, 0x1100, iop::kIopCmdBuffer, 0x24);
    CHECK(!sif.blocked().has_value());
    CHECK_EQ(mem.load32(0x2008), iop::kCmdRpcEnd);
    CHECK_EQ(mem.load32(0x2010), 7u);            // rec_id echoed
    CHECK_EQ(mem.load32(0x201C), 0x6000u);       // client echoed
    CHECK_EQ(mem.load32(0x2020), iop::kCmdRpcBind);
    const std::uint32_t server = mem.load32(0x2024);
    CHECK_EQ(server, iop::kServerIopHeap ^ iop::kServerIdXor);
    CHECK_EQ(dmac.stat() & (1u << dma::ChSif0), 1u << dma::ChSif0);

    // CALL alloc(0x40): the reply waits until the EE handler re-arms SIF0.
    mem.store32(0x4000, 0x40);
    sifDma(sif, mem, 0x4000, iop::kRpcArgsAddr, 4);
    put(mem, 0x1200, {{0, 0x38}, {8, iop::kCmdRpcCall}, {0x20, 1}, {0x24, 4}, {0x28, 0x5000}, {0x2C, 4}, {0x34, server}});
    sifDma(sif, mem, 0x1200, iop::kIopCmdBuffer, 0x38);
    CHECK_EQ(mem.load32(0x5000), 0x80000u);
    CHECK(sif.hasPendingPackets());
    sif.setDChain(true);
    sif.pump();
    CHECK(!sif.hasPendingPackets());
    CHECK_EQ(mem.load32(0x2020), iop::kCmdRpcCall);
    CHECK_EQ(sif.stats().at(iop::kServerIopHeap).calls.at(1), 1u);

    // A bind to a server with no HLE stops the run with a reason.
    sif.setDChain(true);
    put(mem, 0x1300, {{0, 0x24}, {8, iop::kCmdRpcBind}, {0x20, 0x8000F000u}});
    sifDma(sif, mem, 0x1300, iop::kIopCmdBuffer, 0x24);
    CHECK(sif.blocked().has_value());
}

TEST_CASE("iop: AllocSysMemory (iopheap function 4) allocates low and frees through function 2")
{
    runtime::GuestMemory mem;
    std::vector<std::uint8_t> ram(iop::kIopRamSize);
    iop::VirtualDisc disc;
    iop::IopHeap heap(0x80000, 0x100000);
    iop::IopHeapServer server(heap, ram, disc);
    put(mem, 0x4000, {{0, 0x1000}, {4, 0}, {8, 0}}); // {size, mode 0 (low), addr}
    const iop::RpcCall alloc{iop::kServerIopHeap, 4, 0x4000, 12, 0x5000, 4, 0};
    CHECK(server.call(mem, alloc).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0x80000u);
    CHECK(server.call(mem, alloc).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0x81000u);
    mem.store32(0x4100, 0x80000);
    const iop::RpcCall release{iop::kServerIopHeap, 2, 0x4100, 4, 0x5000, 4, 0};
    CHECK(server.call(mem, release).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0u);
    CHECK(server.call(mem, alloc).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0x80000u); // lowest free block again
    mem.store32(0x4004, 1);                  // mode 1 (high) is not modelled: stop
    CHECK(server.call(mem, alloc).status == iop::RpcStatus::Unimplemented);
}

TEST_CASE("iop: LOADFILE records modules and answers KE_NOFILE for missing disc files")
{
    runtime::GuestMemory mem;
    std::vector<std::uint8_t> iopRam(iop::kIopRamSize, 0);
    iop::VirtualDisc disc; // no disc
    iop::LoadFileServer lf(iopRam, disc);
    auto loadArgs = [&](const char* path) {
        for (std::uint32_t i = 0; i < 0x200; ++i) mem.store8(0x4000 + i, 0);
        for (std::uint32_t i = 0; path[i] != '\0'; ++i) mem.store8(0x4008 + i, static_cast<std::uint8_t>(path[i]));
    };
    iop::RpcCall c;
    c.function = 0;
    c.sendAddr = 0x4000;
    c.sendSize = 0x200;
    c.recvAddr = 0x5000;
    c.recvSize = 8;

    loadArgs("rom0:SIO2MAN");
    CHECK(lf.call(mem, c).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0x20u);
    loadArgs("cdrom0:\\LIB31\\PADMAN.IRX;1");
    CHECK(lf.call(mem, c).status == iop::RpcStatus::Done);
    CHECK_EQ(static_cast<std::int32_t>(mem.load32(0x5000)), -203);
    CHECK_EQ(lf.modules().size(), 2u);
    CHECK(lf.modules()[0].found);
    CHECK(!lf.modules()[1].found);

    // SET_ADDR / GET_ADDR on IOP memory.
    put(mem, 0x4000, {{0, 0x100}, {4, 2}, {8, 0xCAFEBABEu}});
    c.function = 2;
    CHECK(lf.call(mem, c).status == iop::RpcStatus::Done);
    put(mem, 0x4000, {{0, 0x100}, {4, 1}});
    c.function = 3;
    CHECK(lf.call(mem, c).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0xBABEu);

    c.function = 9; // SEARCH_MOD_BY_NAME: not implemented, must say so
    CHECK(lf.call(mem, c).status == iop::RpcStatus::Unimplemented);
}

TEST_CASE("iop: CDVD S-command ReadClock answers BCD JST time")
{
    runtime::GuestMemory mem;
    // 2026-12-06 15:04:05 UTC = 2026-12-07 00:04:05 JST
    iop::CdvdSCmdServer s([] { return std::int64_t{1796569445}; });
    iop::RpcCall c;
    c.function = 1;
    c.recvAddr = 0x5000;
    c.recvSize = 16;
    CHECK(s.call(mem, c).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 1u);
    CHECK_EQ(mem.load8(0x5005), 0x05u); // seconds
    CHECK_EQ(mem.load8(0x5006), 0x04u); // minutes
    CHECK_EQ(mem.load8(0x5007), 0x00u); // hours
    CHECK_EQ(mem.load8(0x5009), 0x07u); // day
    CHECK_EQ(mem.load8(0x500A), 0x12u); // month
    CHECK_EQ(mem.load8(0x500B), 0x26u); // year
    c.function = 3;
    c.recvSize = 4;
    CHECK(s.call(mem, c).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x5000), 0x14u);
}

TEST_CASE("iop: pad manager opens port 0 and publishes double-buffered pad records")
{
    runtime::GuestMemory mem;
    iop::PadManager pad(iop::kServerPad1);
    iop::RpcCall c;
    c.function = 1;
    c.sendAddr = c.recvAddr = 0x4000;
    c.sendSize = c.recvSize = 128;
    auto cmd = [&](std::initializer_list<std::uint32_t> words) {
        std::uint32_t off = 0;
        for (std::uint32_t i = 0; i < 32; ++i) mem.store32(0x4000 + 4 * i, 0);
        for (const auto w : words) {
            mem.store32(0x4000 + off, w);
            off += 4;
        }
        return pad.call(mem, c).status == iop::RpcStatus::Done;
    };
    CHECK(cmd({0x10}));
    CHECK_EQ(mem.load32(0x400C), 1u);
    CHECK(cmd({0x0C}));
    CHECK_EQ(mem.load32(0x400C), 2u);
    CHECK(cmd({0x01, 0, 0, 0, 0x6000}));
    CHECK_EQ(mem.load32(0x400C), 1u);
    CHECK(cmd({0x01, 1, 0, 0, 0x6100}));

    pad.vblank(mem);
    CHECK_EQ(mem.load32(0x6000 + 0x58), 1u);   // record 0 written, frame 1
    CHECK_EQ(mem.load8(0x6000 + 0x70), 6u);    // STABLE
    CHECK_EQ(mem.load8(0x6000 + 0x01), 0x41u); // digital
    CHECK_EQ(mem.load8(0x6000 + 0x60), 4u);    // length
    CHECK_EQ(mem.load8(0x6100 + 0x70), 0u);    // port 1 disconnected

    CHECK(cmd({0x06, 0, 0, 1, 3})); // analog, locked
    CHECK_EQ(mem.load32(0x4014), 1u);
    iop::PadInput in;
    in.buttons = 0x4000; // PAD_CROSS
    pad.setInput(in);
    pad.vblank(mem);
    CHECK_EQ(mem.load32(0x6080 + 0x58), 2u);   // the other record, frame 2
    CHECK_EQ(mem.load8(0x6080 + 0x01), 0x73u);
    CHECK_EQ(mem.load8(0x6080 + 0x60), 8u);
    CHECK_EQ(mem.load8(0x6080 + 0x02), 0xFFu); // low button byte: nothing pressed
    CHECK_EQ(mem.load8(0x6080 + 0x03), 0xBFu); // cross is active low
    CHECK_EQ(mem.load8(0x6080 + 0x04), 0x80u); // right stick centred

    CHECK(!cmd({0x07, 0, 0}));                 // actuator direction: not modelled, says so
}

TEST_CASE("iop: DiskReady answers complete on both server ids the game's libcdvd uses")
{
    runtime::GuestMemory mem;
    for (const auto id : {iop::kServerCdDiskReady, iop::kServerCdDiskReady2}) {
        iop::CdvdStatusServer s(id);
        iop::RpcCall c;
        c.serverId = id;
        c.sendAddr = 0x3000;
        c.sendSize = 4;
        c.recvAddr = 0x3100;
        c.recvSize = 4;
        mem.store32(0x3100, 0);
        CHECK(s.call(mem, c).status == iop::RpcStatus::Done);
        CHECK_EQ(mem.load32(0x3100), 2u);
        CHECK_EQ(std::string(s.name()), std::string("cdvd-diskready"));
    }
}

TEST_CASE("iop: the header-only command 0x80000004 is accepted without effect; with a payload it blocks")
{
    runtime::GuestMemory mem;
    dma::Dmac dmac;
    iop::Sif sif(mem, dmac);
    put(mem, 0x1000, {{0, 0x10}, {8, iop::kCmdDmaNotify}, {12, 0}});
    sifDma(sif, mem, 0x1000, iop::kIopCmdBuffer, 0x10);
    CHECK(!sif.blocked().has_value());
    CHECK_EQ(sif.dmaNotifies(), 1u);
    put(mem, 0x1000, {{0, 0x14}, {8, iop::kCmdDmaNotify}, {12, 0}, {16, 1}});
    sifDma(sif, mem, 0x1000, iop::kIopCmdBuffer, 0x14);
    CHECK(sif.blocked().has_value());
}
