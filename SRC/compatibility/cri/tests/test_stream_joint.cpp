// Native IOP stream joints (SJUNI behaviour read from CRI_ADXI.IRX) and their SJX functions.
#include "support/test_framework.hpp"

#include "p3fes/cri/sjx.hpp"
#include "p3fes/cri/stream_joint.hpp"

#include <cstring>

using namespace p3fes;

TEST_CASE("cri sjuni: mode 1 splits on get and merges adjacent chunks")
{
    cri::UnifiedJoint j(1, 0x40); // 4 nodes
    CHECK_EQ(j.freeNodes(), 4u);
    CHECK(!j.putChunk(0, {0x1000, 0x100}));
    CHECK(!j.putChunk(0, {0x1100, 0x80})); // adjacent to the tail: merged
    CHECK_EQ(j.freeNodes(), 3u);
    std::int32_t n = 0;
    CHECK(!j.numData(0, n));
    CHECK_EQ(n, 0x180);
    cri::Chunk c;
    CHECK(!j.getChunk(0, 0x40, c));
    CHECK_EQ(c.address, 0x1000u);
    CHECK_EQ(c.size, 0x40);
    CHECK(!j.ungetChunk(0, c)); // adjacent to the head: merged back
    CHECK(!j.numData(0, n));
    CHECK_EQ(n, 0x180);
    CHECK(!j.getChunk(0, 0x1000, c)); // more than the first chunk: the whole chunk
    CHECK_EQ(c.size, 0x180);
    CHECK_EQ(j.freeNodes(), 4u);
    CHECK(!j.getChunk(0, 0x10, c)); // empty lane
    CHECK_EQ(c.address, 0u);
    CHECK(j.getChunk(4, 0x10, c).has_value()); // invalid lane
}

TEST_CASE("cri sjuni: other modes give whole chunks only, node pool runs out")
{
    cri::UnifiedJoint j(0, 0x20); // 2 nodes
    CHECK(!j.putChunk(1, {0x2000, 0x10}));
    CHECK(!j.putChunk(1, {0x2010, 0x10})); // no merging
    CHECK_EQ(j.freeNodes(), 0u);
    CHECK(j.putChunk(1, {0x3000, 0x10}).has_value());
    CHECK(!j.putChunk(1, {0, 0x10}));   // null chunk ignored
    CHECK(!j.putChunk(1, {0x4000, 0})); // empty chunk ignored
    std::int32_t avail = 0;
    bool ok = false;
    CHECK(!j.isGetChunk(1, 0x8, avail, ok));
    CHECK(!ok);
    CHECK_EQ(avail, 0x10);
    CHECK(!j.isGetChunk(1, 0x10, avail, ok));
    CHECK(ok);
    cri::Chunk c;
    CHECK(!j.getChunk(1, 0x8, c));
    CHECK_EQ(c.size, 0);
    CHECK(!j.getChunk(1, 0x10, c));
    CHECK_EQ(c.address, 0x2000u);
    j.reset();
    CHECK_EQ(j.freeNodes(), 2u);
}

namespace {

constexpr std::uint32_t kArgs = 0x00100000, kRecv = 0x00100100;

struct SjxRig {
    runtime::GuestMemory mem;
    dma::Dmac dmac;
    iop::Sif sif{mem, dmac};
    cri::DtxServer dtx{sif, mem};
    cri::StreamJoints joints;
    cri::SjxIop sjx{dtx, joints};
    iop::RpcResult rpc(std::uint32_t fn, std::initializer_list<std::uint32_t> args, std::uint32_t recvSize = 16)
    {
        std::uint32_t at = kArgs;
        for (const auto v : args) {
            mem.store32(at, v);
            at += 4;
        }
        iop::RpcCall c;
        c.serverId = cri::kServerDtx;
        c.function = 0x400 + fn;
        c.sendAddr = kArgs;
        c.sendSize = static_cast<std::uint32_t>(args.size() * 4);
        c.recvAddr = kRecv;
        c.recvSize = recvSize;
        return dtx.call(mem, c);
    }
};

bool done(const iop::RpcResult& r) { return r.status == iop::RpcStatus::Done; }

} // namespace

TEST_CASE("cri sjx: create, put, get and destroy through DTX functions")
{
    SjxRig r;
    CHECK(done(r.rpc(0x22, {1, 0x80000, 0x100})));
    const auto h = r.mem.load32(kRecv);
    CHECK_EQ(h, cri::StreamJoints::kUnifiedHandleBase);
    CHECK(done(r.rpc(0x24, {h})));
    CHECK_EQ(r.mem.load32(kRecv), 0x2E534FA3u);
    CHECK(done(r.rpc(0x28, {h, 0, 0x90000, 0x800})));
    CHECK(done(r.rpc(0x29, {h, 0})));
    CHECK_EQ(r.mem.load32(kRecv), 0x800u);
    CHECK(done(r.rpc(0x2A, {h, 0, 0x100})));
    CHECK_EQ(r.mem.load32(kRecv), 1u);
    CHECK_EQ(r.mem.load32(kRecv + 4), 0x800u);
    CHECK(done(r.rpc(0x26, {h, 0, 0x100})));
    CHECK_EQ(r.mem.load32(kRecv), 0x90000u);
    CHECK_EQ(r.mem.load32(kRecv + 4), 0x100u);
    CHECK(done(r.rpc(0x27, {h, 0, 0x90000, 0x100})));
    CHECK(done(r.rpc(0x25, {h})));
    CHECK(done(r.rpc(0x29, {h, 0})));
    CHECK_EQ(r.mem.load32(kRecv), 0u);
    CHECK(!done(r.rpc(0x26, {h, 4, 0x10}))); // invalid lane stops
    CHECK(done(r.rpc(0x23, {h})));
    CHECK(!done(r.rpc(0x25, {h})));
    CHECK(!done(r.rpc(0x20, {0, 0, 0})));
}
