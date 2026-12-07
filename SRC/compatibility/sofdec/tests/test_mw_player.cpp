// Native Sofdec player: the mwPly calls as the game makes them, on a tiny hand-made SFD.
#include "support/test_framework.hpp"

#include "p3fes/sofdec/mw_player.hpp"

#include <vector>

using namespace p3fes;
using sofdec::MwPlayer;
using sofdec::PlayStatus;

namespace {

class BitWriter {
public:
    void bits(const char* s)
    {
        for (; *s; ++s)
            if (*s == '0' || *s == '1') bit(*s == '1');
    }
    void value(std::uint32_t v, int n)
    {
        for (int i = n - 1; i >= 0; --i) bit(((v >> i) & 1) != 0);
    }
    void startCode(std::uint8_t code)
    {
        while (n_ != 0) bit(false);
        out.insert(out.end(), {0, 0, 1, code});
    }
    std::vector<std::uint8_t> out;

private:
    void bit(bool b)
    {
        cur_ = static_cast<std::uint8_t>((cur_ << 1) | (b ? 1 : 0));
        if (++n_ == 8) {
            out.push_back(cur_);
            cur_ = 0;
            n_ = 0;
        }
    }
    std::uint8_t cur_ = 0;
    int n_ = 0;
};

// MPEG-1 video of `pictures` grey 16x16 I pictures (luma 135), 29.97 fps, in a program stream.
// An ADX stream: stereo, 48 kHz, `groups` block pairs of constant +1 nibbles, then the footer.
std::vector<std::uint8_t> tinyAdx(int groups)
{
    std::vector<std::uint8_t> h(0x2C, 0);
    h[0] = 0x80;
    h[3] = 0x2C - 4;
    h[4] = 3;
    h[5] = 18;
    h[6] = 4;
    h[7] = 2;
    h[9] = 0x00;
    h[10] = 0xBB;
    h[11] = 0x80;
    h[0x11] = 0xF4;
    h[0x10] = 0x01;
    h[0x12] = 4;
    const char* c = "(c)CRI";
    for (int i = 0; i < 6; ++i) h[0x2C - 6 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(c[i]);
    for (int g = 0; g < groups * 2; ++g) {
        h.push_back(0);
        h.push_back(10);
        h.insert(h.end(), 16, 0x11);
    }
    h.push_back(0x80);
    h.push_back(0x01);
    h.insert(h.end(), 16, 0);
    return h;
}

std::vector<std::uint8_t> tinySfd(int pictures, int audioGroups = 0)
{
    BitWriter w;
    w.startCode(0xB3);
    w.value(16, 12);
    w.value(16, 12);
    w.value(1, 4);
    w.value(4, 4);
    w.value(0x3FFFF, 18);
    w.value(1, 1);
    w.value(20, 10);
    w.value(0, 3);
    for (int i = 0; i < pictures; ++i) {
        w.startCode(0x00);
        w.value(static_cast<std::uint32_t>(i), 10);
        w.value(1, 3);
        w.value(0xFFFF, 16);
        w.value(0, 1);
        w.startCode(0x01);
        w.value(1, 5);
        w.value(0, 1);
        w.bits("1 1 101 111 10"); // address +1, intra, luma DC size 3 diff +7, EOB
        for (int b = 1; b < 4; ++b) w.bits("100 10");
        for (int b = 0; b < 2; ++b) w.bits("00 10");
    }
    w.startCode(0xB7);
    std::vector<std::uint8_t> s = {0, 0, 1, 0xBA, 0x21, 0x00, 0x01, 0x00, 0x01, 0x80, 0x00, 0x01};
    if (audioGroups > 0) {
        const auto a = tinyAdx(audioGroups);
        const std::size_t alen = 1 + a.size();
        s.insert(s.end(), {0, 0, 1, 0xC0, static_cast<std::uint8_t>(alen >> 8), static_cast<std::uint8_t>(alen), 0x0F});
        s.insert(s.end(), a.begin(), a.end());
    }
    const std::size_t len = 1 + w.out.size();
    s.insert(s.end(), {0, 0, 1, 0xE0, static_cast<std::uint8_t>(len >> 8), static_cast<std::uint8_t>(len), 0x0F});
    s.insert(s.end(), w.out.begin(), w.out.end());
    s.insert(s.end(), {0, 0, 1, 0xB9});
    return s;
}

struct Rig {
    runtime::GuestMemory mem;
    ee::EEState s{};
    double now = 0;
    std::vector<std::string> opened;
    sound::Mixer mixer;
    MwPlayer player;

    Rig()
        : player([this] {
              sofdec::MwPlayerConfig c;
              c.openFile = [this](const std::string& n) -> std::optional<std::vector<std::uint8_t>> {
                  opened.push_back(n);
                  if (n == "SFD/TINY.SFD") return tinySfd(2);
                  if (n == "SFD/LOUD.SFD") return tinySfd(2, 4);
                  return std::nullopt;
              };
              c.guestSeconds = [this] { return now; };
              c.openAudio = [this](const std::string& n, unsigned ch, std::uint32_t rate) { return mixer.open(n, ch, rate); };
              return c;
          }())
    {
    }

    std::uint32_t call(hle::HookOutcome (MwPlayer::*fn)(ee::EEState&, runtime::GuestMemory&), std::uint32_t a0,
                       std::uint32_t a1 = 0)
    {
        s.r(4).setU64(0, a0);
        s.r(5).setU64(0, a1);
        const auto o = (player.*fn)(s, mem);
        CHECK(o.action == hle::HookOutcome::Action::Return);
        return s.r(2).u32(0);
    }

    // Creation as the game does it: cprm with the size, CalcWork, the game's allocation, Create.
    std::uint32_t create()
    {
        const std::uint32_t cprm = 0x00100000;
        mem.fill(cprm, 0x30, 0);
        mem.store32(cprm + 0x08, 16);
        mem.store32(cprm + 0x0C, 16);
        const std::uint32_t size = call(&MwPlayer::calcWorkCprmSfd, cprm);
        CHECK_EQ(size, 16u * 16u * 4u + 0x40u);
        mem.store32(cprm + 0x1C, size);
        mem.store32(cprm + 0x18, 0x00200010); // not 64-byte aligned on purpose
        return call(&MwPlayer::createSofdec, cprm);
    }

    void name(const char* n)
    {
        std::size_t i = 0;
        for (; n[i]; ++i) mem.store8(0x00101000 + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(n[i]));
        mem.store8(0x00101000 + static_cast<std::uint32_t>(i), 0);
    }
};

constexpr std::uint32_t kFrm = 0x00102000;

} // namespace

TEST_CASE("sofdec: frames are paced by guest time, released, and the movie ends")
{
    Rig r;
    const std::uint32_t h = r.create();
    CHECK_EQ(h, 0x00200010u);
    r.call(&MwPlayer::setFrmSync, h, 0);
    r.name("SFD/TINY.SFD");
    r.call(&MwPlayer::startFname, h, 0x00101000);
    CHECK_EQ(r.call(&MwPlayer::getStat, h), 2u);

    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK_EQ(r.mem.load32(kFrm), 0x00200040u); // aligned inside the work buffer
    CHECK_EQ(r.mem.load32(kFrm + 0x0C), 16u);
    CHECK_EQ(r.mem.load32(kFrm + 0x10), 16u);
    CHECK_EQ(r.mem.load32(kFrm + 0x14), 1u);
    CHECK_EQ(r.mem.load32(kFrm + 0x18), 1u);
    CHECK_EQ(r.mem.load32(kFrm + 0x24), 0u);
    CHECK_EQ(r.mem.load32(0x00200040), 0x808B8B8Bu); // grey 139, alpha 0x80
    r.call(&MwPlayer::relCurFrm, h);

    // Same guest time: the second frame is not due yet.
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK_EQ(r.mem.load32(kFrm), 0u);
    r.call(&MwPlayer::relCurFrm, h);

    r.now = 1.0 / 29.97 + 1e-6;
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK(r.mem.load32(kFrm) != 0u);
    CHECK_EQ(r.mem.load32(kFrm + 0x24), 1u);
    // Held until released.
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK_EQ(r.mem.load32(kFrm), 0u);
    r.call(&MwPlayer::relCurFrm, h);

    r.now = 1.0;
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK_EQ(r.mem.load32(kFrm), 0u);
    CHECK_EQ(r.call(&MwPlayer::getStat, h), 3u);
    CHECK_EQ(r.player.framesShown(h), 2u);
    r.call(&MwPlayer::destroy, h);
    CHECK_EQ(r.call(&MwPlayer::getStat, h), 4u); // invalid handle
}

TEST_CASE("sofdec: late frames are dropped, looping restarts until released")
{
    Rig r;
    const std::uint32_t h = r.create();
    r.name("SFD/TINY.SFD");
    r.call(&MwPlayer::startFnameLp, h, 0x00101000);
    r.now = 1.5 / 29.97; // frame 1 is due, frame 0 is late
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK_EQ(r.mem.load32(kFrm + 0x24), 1u);
    r.call(&MwPlayer::relCurFrm, h);
    r.now = 1.0; // past the end: loops to the first frame
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK(r.mem.load32(kFrm) != 0u);
    CHECK_EQ(r.mem.load32(kFrm + 0x24), 0u);
    CHECK_EQ(r.call(&MwPlayer::getStat, h), 2u);
    r.call(&MwPlayer::relCurFrm, h);
    r.call(&MwPlayer::releaseLp, h);
    r.now = 2.0;
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    r.call(&MwPlayer::relCurFrm, h);
    CHECK_EQ(r.call(&MwPlayer::getStat, h), 3u);
}

TEST_CASE("sofdec: a missing file is an error status, not a stall")
{
    Rig r;
    const std::uint32_t h = r.create();
    r.name("SFD/NONE.SFD");
    r.call(&MwPlayer::startFname, h, 0x00101000);
    CHECK_EQ(r.call(&MwPlayer::getStat, h), 4u);
    CHECK_EQ(r.opened.size(), 1u);
    CHECK_EQ(r.opened[0], std::string("SFD/NONE.SFD"));
}

TEST_CASE("sofdec: frame layout is 16-pixel columns, each column top to bottom")
{
    video::Picture p;
    p.width = p.displayWidth = 32;
    p.height = p.displayHeight = 16;
    p.y.assign(32 * 16, 16);
    p.cb.assign(16 * 8, 128);
    p.cr.assign(16 * 8, 128);
    p.y[0 * 32 + 16] = 235; // first pixel of the second column
    p.y[1 * 32 + 0] = 235;  // second row of the first column
    std::vector<std::uint8_t> out;
    MwPlayer::toColumns(p, 0x80, out);
    CHECK_EQ(out.size(), 32u * 16u * 4u);
    CHECK_EQ(out[0], 0);
    CHECK_EQ(out[64], 255);           // row 1 of column 0
    CHECK_EQ(out[16 * 64], 255);      // row 0 of column 1
    CHECK_EQ(out[16 * 64 + 4], 0);
}

TEST_CASE("sofdec: the movie's ADX track is decoded into a mixer stream and stopped on destroy")
{
    Rig r;
    const std::uint32_t h = r.create();
    r.name("SFD/LOUD.SFD");
    r.call(&MwPlayer::startFname, h, 0x00101000);
    CHECK_EQ(r.mixer.streams(), 1u);
    std::vector<std::int16_t> out;
    r.mixer.addSink([&](std::span<const std::int16_t> s) { out.insert(out.end(), s.begin(), s.end()); });
    r.mixer.render(4);
    CHECK_EQ(out[0], 10); // first sample: nibble +1 * scale 10
    CHECK_EQ(out[1], 10);
    r.call(&MwPlayer::destroy, h);
    r.mixer.render(1);
    CHECK_EQ(r.mixer.streams(), 0u);
}

TEST_CASE("sofdec: a movie without sound plays silently")
{
    Rig r;
    const std::uint32_t h = r.create();
    r.name("SFD/TINY.SFD");
    r.call(&MwPlayer::startFname, h, 0x00101000);
    CHECK_EQ(r.mixer.streams(), 0u);
    r.call(&MwPlayer::getCurFrm, h, kFrm);
    CHECK(r.mem.load32(kFrm) != 0u);
}
