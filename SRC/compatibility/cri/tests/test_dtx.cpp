// CRI DTX IOP side: channel creation, user functions and one ping-pong exchange (synthetic data).
#include "support/test_framework.hpp"

#include "p3fes/cri/dtx.hpp"

#include <cstring>

using namespace p3fes;

namespace {

constexpr std::uint32_t kArgs = 0x00100000, kRecv = 0x00100100, kEeBuf = 0x00200000, kIopBuf = 0x00080000;

struct Rig {
    runtime::GuestMemory mem;
    dma::Dmac dmac;
    iop::Sif sif{mem, dmac};
    cri::DtxServer dtx{sif, mem};
    Rig()
    {
        sif.setDataListener([this](std::uint32_t d, std::uint32_t s) { return dtx.onIopData(d, s); });
    }
    iop::RpcResult rpc(std::uint32_t fn, std::initializer_list<std::uint32_t> args, std::uint32_t recvSize = 4)
    {
        std::uint32_t at = kArgs;
        for (const auto v : args) {
            mem.store32(at, v);
            at += 4;
        }
        iop::RpcCall c;
        c.serverId = cri::kServerDtx;
        c.function = fn;
        c.sendAddr = kArgs;
        c.sendSize = static_cast<std::uint32_t>(args.size() * 4);
        c.recvAddr = kRecv;
        c.recvSize = recvSize;
        return dtx.call(mem, c);
    }
    // The EE's DTX send: sequence in the trailer, then sceSifSetDma of the whole buffer.
    void eeSend(std::uint32_t size, std::uint32_t seq)
    {
        mem.store32(kEeBuf + size - 0x40 + 0x3C, seq);
        mem.store32(0x00110000, kEeBuf);
        mem.store32(0x00110004, kIopBuf);
        mem.store32(0x00110008, size);
        mem.store32(0x0011000C, 0);
        sif.setDma(0x00110000, 1);
    }
};

bool done(const iop::RpcResult& r) { return r.status == iop::RpcStatus::Done; }

} // namespace

TEST_CASE("cri dtx: create validates like CRI_ADXI and returns a handle")
{
    Rig r;
    CHECK(done(r.rpc(2, {1, kEeBuf + 0x20, kIopBuf, 0x880})));
    CHECK_EQ(r.mem.load32(kRecv), 0u); // EE buffer not 64-aligned
    CHECK(done(r.rpc(2, {16, kEeBuf, kIopBuf, 0x880})));
    CHECK_EQ(r.mem.load32(kRecv), 0u); // id out of range
    CHECK(done(r.rpc(2, {1, kEeBuf, kIopBuf, 0x880})));
    CHECK_EQ(r.mem.load32(kRecv), cri::DtxServer::kHandleBase + cri::DtxServer::kHandleStride);
    CHECK(done(r.rpc(2, {1, kEeBuf, kIopBuf, 0x880})));
    CHECK_EQ(r.mem.load32(kRecv), 0u); // already active
    CHECK(done(r.rpc(3, {cri::DtxServer::kHandleBase + cri::DtxServer::kHandleStride})));
    CHECK(!r.dtx.channel(1).active);
    CHECK(!done(r.rpc(3, {0x1234})));
}

TEST_CASE("cri dtx: user functions edit the buffer in place; unregistered ones stop")
{
    Rig r;
    CHECK(!done(r.rpc(0x40A, {1, 2, 3})));
    r.dtx.setUserFunction(0xA, [](std::vector<std::uint8_t>& b) {
        std::uint32_t v = 0;
        std::memcpy(&v, b.data() + 4, 4);
        v += 1;
        std::memcpy(b.data(), &v, 4);
        return iop::RpcResult{};
    });
    CHECK(done(r.rpc(0x40A, {1, 41, 3})));
    CHECK_EQ(r.mem.load32(kRecv), 42u);
}

TEST_CASE("cri dtx: an EE transfer is received, answered with the next sequence and copied back")
{
    Rig r;
    r.rpc(2, {3, kEeBuf, kIopBuf, 0x80});
    r.mem.store32(kEeBuf, 0xAABBCCDD);
    r.eeSend(0x80, 1);
    CHECK(r.sif.blocked().has_value()); // no handler attached: blocks with a reason
    Rig q;
    q.rpc(2, {3, kEeBuf, kIopBuf, 0x80});
    std::uint32_t seen = 0;
    q.dtx.attach(3, {[&](std::span<const std::uint8_t> d) {
                         std::memcpy(&seen, d.data(), 4);
                         return std::optional<std::string>{};
                     },
                     [](std::span<std::uint8_t> out) {
                         const std::uint32_t v = 0x11223344;
                         std::memcpy(out.data(), &v, 4);
                         return std::optional<std::string>{};
                     }});
    q.mem.store32(kEeBuf, 0xAABBCCDD);
    q.eeSend(0x80, 1);
    CHECK(!q.sif.blocked().has_value());
    CHECK_EQ(seen, 0xAABBCCDDu);
    CHECK_EQ(q.mem.load32(kEeBuf), 0x11223344u);
    CHECK_EQ(q.mem.load32(kEeBuf + 0x80 - 0x40 + 0x3C), 2u); // IOP sequence = EE's + 1
    q.eeSend(0x80, 1);                                       // stale sequence: ignored
    CHECK_EQ(q.dtx.channel(3).exchanges, 1u);
    q.eeSend(0x80, 3);
    CHECK_EQ(q.dtx.channel(3).exchanges, 2u);
    CHECK_EQ(q.mem.load32(kEeBuf + 0x80 - 0x40 + 0x3C), 4u);
}

#include "p3fes/cri/sjrmt.hpp"

TEST_CASE("cri sjrmt: attach on function 3, empty exchanges, unknown handles stop")
{
    Rig r;
    cri::StreamJoints joints;
    cri::Sjrmt sj(r.dtx, joints);
    r.rpc(2, {0, kEeBuf, kIopBuf, 0x880});
    CHECK(done(r.rpc(0x403, {0, 0, 0, 0}, 0)));
    CHECK(sj.attached());
    r.mem.store32(kEeBuf, 0);           // no chunks from the EE
    r.mem.store32(kEeBuf + 0x40, 0x55); // stale reply content gets the count overwritten
    r.eeSend(0x880, 1);
    CHECK(!r.sif.blocked().has_value());
    CHECK_EQ(r.mem.load32(kEeBuf), 0u);
    CHECK_EQ(r.dtx.channel(0).exchanges, 1u);
    r.mem.store32(kEeBuf, 1);
    r.eeSend(0x880, 3);
    CHECK(r.sif.blocked().has_value());
    CHECK(!done(r.rpc(0x400, {1, 2, 3, 4}))); // IOP joint 2 does not exist
}

TEST_CASE("cri sjrmt: the exchange hands lane chunks to the EE and puts returned ones on lane 1")
{
    Rig r;
    cri::StreamJoints joints;
    cri::Sjrmt sj(r.dtx, joints);
    const auto j = joints.createUnified(1, 0x100);
    r.rpc(2, {0, kEeBuf, kIopBuf, 0x880});
    CHECK(done(r.rpc(0x400, {0x1234, j, 1, 0x00300000}, 16))); // direction 1: lane 0
    const auto h = r.mem.load32(kRecv);
    CHECK_EQ(h, cri::Sjrmt::kHandleBase);
    CHECK_EQ(sj.slots()[0].lane, 0u);
    CHECK(done(r.rpc(0x402, {h, 0x77}, 0)));
    CHECK(done(r.rpc(0x403, {}, 0)));
    joints.find(j)->putChunk(0, {0x00090000, 0x800});
    joints.find(j)->putChunk(0, {0x000A0000, 0x400});
    r.mem.store32(kEeBuf, 0);
    r.eeSend(0x880, 1);
    CHECK(!r.sif.blocked().has_value());
    CHECK_EQ(r.mem.load32(kEeBuf), 2u);
    CHECK_EQ(r.mem.load32(kEeBuf + 0x10) >> 16, 0x77u); // flag 0, lane 0, tag
    CHECK_EQ(r.mem.load32(kEeBuf + 0x14), 0x00300000u);
    CHECK_EQ(r.mem.load32(kEeBuf + 0x18), 0x00090000u);
    CHECK_EQ(r.mem.load32(kEeBuf + 0x2C), 0x400u);
    // The EE returns the first chunk filled: it goes onto lane 1.
    r.mem.store32(kEeBuf, 1);
    r.mem.store32(kEeBuf + 0x10, 0);
    r.mem.store32(kEeBuf + 0x14, h);
    r.mem.store32(kEeBuf + 0x18, 0x00090000);
    r.mem.store32(kEeBuf + 0x1C, 0x800);
    r.eeSend(0x880, 3);
    CHECK(!r.sif.blocked().has_value());
    std::int32_t n = 0;
    joints.find(j)->numData(1, n);
    CHECK_EQ(n, 0x800);
    CHECK_EQ(r.mem.load32(kEeBuf), 0u); // lane 0 is empty now
    CHECK(done(r.rpc(0x401, {h}, 0)));
    CHECK(!sj.slots()[0].used);
}

#include "p3fes/cri/ps2rna.hpp"
#include "p3fes/sound/mixer.hpp"

#include <memory>

TEST_CASE("cri ps2rna: engine init returns the output mode; mode 0xB accepts 0-2")
{
    Rig r;
    cri::StreamJoints joints;
    cri::Ps2rnaIop rna(r.dtx, joints);
    CHECK(done(r.rpc(0x40C, {48000})));
    CHECK_EQ(r.mem.load32(kRecv), 0u);
    CHECK_EQ(rna.baseFrequency(), 48000u);
    CHECK(!done(r.rpc(0x40B, {2}, 0))); // restart of a running engine: not replaced
    Rig q;
    cri::Ps2rnaIop rna2(q.dtx, joints);
    CHECK(done(q.rpc(0x40B, {7}, 0)));
    CHECK_EQ(rna2.outputMode(), 0u);
    Rig p;
    cri::Ps2rnaIop rna3(p.dtx, joints);
    CHECK(done(p.rpc(0x40B, {2}, 0)));
    CHECK(done(p.rpc(0x40C, {44100})));
    CHECK_EQ(p.mem.load32(kRecv), 2u);
    CHECK(!done(p.rpc(0x40D, {})));
}

TEST_CASE("cri ps2rna: players, settings commands on channel 1 and the vblank discard")
{
    Rig r;
    cri::StreamJoints joints;
    cri::Ps2rnaIop rna(r.dtx, joints);
    CHECK(done(r.rpc(0x40C, {48000})));
    CHECK(!done(r.rpc(0x40A, {16, 0, 0}, 0))); // channel 1 does not exist yet
    r.rpc(2, {1, kEeBuf, kIopBuf, 0x880});
    CHECK(done(r.rpc(0x40A, {16, 0x100, 0x200}, 0)));
    CHECK(rna.engineSetUp());
    const auto j0 = joints.createUnified(1, 0x100), j1 = joints.createUnified(1, 0x100);
    CHECK(!done(r.rpc(0x408, {2, 2, j0, j1}))); // core 2: PSM_Create refuses
    CHECK(done(r.rpc(0x408, {2, 0, j0, j1})));
    const auto h = r.mem.load32(kRecv);
    CHECK_EQ(h, cri::Ps2rnaIop::kHandleBase);
    CHECK_EQ(rna.players()[0].frequency, 48000u);
    // Commands: 4 frequency, 5 volume, 8 discard, 20 skipped.
    auto cmd = [&](unsigned i, std::uint32_t c, std::uint32_t a, std::uint32_t b) {
        r.mem.store32(kEeBuf + 0x10 + i * 0x10, c);
        r.mem.store32(kEeBuf + 0x14 + i * 0x10, h);
        r.mem.store32(kEeBuf + 0x18 + i * 0x10, a);
        r.mem.store32(kEeBuf + 0x1C + i * 0x10, b);
    };
    r.mem.store32(kEeBuf, 4);
    cmd(0, 4, 44100, 0);
    cmd(1, 5, 0, 0x7F);
    cmd(2, 8, 1, 0);
    cmd(3, 20, 0, 0);
    r.eeSend(0x880, 1);
    CHECK(!r.sif.blocked().has_value());
    CHECK_EQ(rna.players()[0].frequency, 44100u);
    CHECK_EQ(rna.players()[0].channelVolume[1], 0x7Fu);
    CHECK_EQ(r.mem.load32(kEeBuf), 0u); // the IOP reports no entries
    joints.find(j0)->putChunk(1, {0x90000, 0x800});
    joints.find(j1)->putChunk(1, {0xA0000, 0x800});
    CHECK(!rna.vblank().has_value());
    std::int32_t n = 0;
    joints.find(j1)->numData(1, n);
    CHECK_EQ(n, 0);
    joints.find(j1)->numData(0, n);
    CHECK_EQ(n, 0x800);
    // Without an audio output, start is not replaced.
    r.mem.store32(kEeBuf, 1);
    cmd(0, 0, 0, 0);
    r.eeSend(0x880, 3);
    CHECK(r.sif.blocked().has_value());
    CHECK(done(r.rpc(0x409, {h}, 0)));
    CHECK(!rna.players()[0].used);
}

TEST_CASE("cri ps2rna: a started player plays lane 1 PCM at its frequency and returns the chunks")
{
    Rig r;
    cri::StreamJoints joints;
    sound::Mixer mixer;
    std::shared_ptr<sound::PcmStream> opened;
    cri::PcmOutput out;
    out.iopRam = std::span<const std::uint8_t>(r.sif.iopRam());
    out.open = [&](const std::string& name, unsigned ch, std::uint32_t rate) {
        opened = mixer.open(name, ch, rate);
        return opened;
    };
    cri::Ps2rnaIop rna(r.dtx, joints, {}, out);
    CHECK(done(r.rpc(0x40C, {48000})));
    r.rpc(2, {1, kEeBuf, kIopBuf, 0x880});
    CHECK(done(r.rpc(0x40A, {16, 0x100, 0x200}, 0)));
    const auto j0 = joints.createUnified(1, 0x100), j1 = joints.createUnified(1, 0x100);
    CHECK(done(r.rpc(0x408, {2, 0, j0, j1})));
    const auto h = r.mem.load32(kRecv);
    // Left samples 1000 + i, right -1000 - i, 0x400 bytes (512 samples) each.
    auto& ram = r.sif.iopRam();
    for (int i = 0; i < 512; ++i) {
        const auto l = static_cast<std::uint16_t>(1000 + i), rr = static_cast<std::uint16_t>(-1000 - i);
        ram[0x90000 + 2 * i] = static_cast<std::uint8_t>(l);
        ram[0x90001 + 2 * i] = static_cast<std::uint8_t>(l >> 8);
        ram[0xA0000 + 2 * i] = static_cast<std::uint8_t>(rr);
        ram[0xA0001 + 2 * i] = static_cast<std::uint8_t>(rr >> 8);
    }
    joints.find(j0)->putChunk(1, {0x90000, 0x400});
    joints.find(j1)->putChunk(1, {0xA0000, 0x400});
    auto cmd = [&](unsigned i, std::uint32_t c, std::uint32_t a, std::uint32_t b) {
        r.mem.store32(kEeBuf + 0x10 + i * 0x10, c);
        r.mem.store32(kEeBuf + 0x14 + i * 0x10, h);
        r.mem.store32(kEeBuf + 0x18 + i * 0x10, a);
        r.mem.store32(kEeBuf + 0x1C + i * 0x10, b);
    };
    r.mem.store32(kEeBuf, 2);
    cmd(0, 4, 24000, 0);
    cmd(1, 0, 0, 0);
    r.eeSend(0x880, 1);
    CHECK(!r.sif.blocked().has_value());
    CHECK(rna.players()[0].playing);
    CHECK(opened != nullptr);
    CHECK(!rna.vblank(1.0).has_value()); // first tick only sets the clock
    CHECK_EQ(opened->framesQueued(), 0u);
    // 0.015 s at 24 kHz = 360 samples due: one 256-sample block.
    CHECK(!rna.vblank(1.015).has_value());
    CHECK_EQ(opened->framesQueued(), 256u);
    CHECK_EQ(rna.players()[0].blocks, 1u);
    std::int32_t n = 0;
    joints.find(j0)->numData(0, n);
    CHECK_EQ(n, 0x200);
    joints.find(j1)->numData(1, n);
    CHECK_EQ(n, 0x200);
    // 0.1 s more: two blocks are left, the rest of what is due is starved.
    CHECK(!rna.vblank(1.115).has_value());
    CHECK_EQ(rna.players()[0].blocks, 2u);
    CHECK(rna.players()[0].starved >= 7u);
    // The stream holds left/right interleaved samples in order.
    mixer.render(1);
    CHECK(mixer.peak() >= 1000);
    // Stop clears; destroy closes the stream.
    r.mem.store32(kEeBuf, 1);
    cmd(0, 1, 0, 0);
    r.eeSend(0x880, 3);
    CHECK(!rna.players()[0].playing);
    CHECK_EQ(opened->framesQueued(), 0u);
    CHECK(done(r.rpc(0x409, {h}, 0)));
    CHECK(opened->closed());
}
