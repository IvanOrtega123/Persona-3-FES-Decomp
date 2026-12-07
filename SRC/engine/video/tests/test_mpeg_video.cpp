// MPEG-1 video decoding of small hand-written streams, and (when P3FES_SFD_DIR names the
// extracted SFD folder) of the game's own movies.
#include "support/test_framework.hpp"

#include "p3fes/video/mpeg_video.hpp"
#include "p3fes/video/program_stream.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace p3fes::video;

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
    void align()
    {
        while (n_ != 0) bit(false);
    }
    void startCode(std::uint8_t code)
    {
        align();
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

// A 16x16 MPEG-1 sequence header at 29.97 fps with default matrices.
void sequenceHeader(BitWriter& w)
{
    w.startCode(0xB3);
    w.value(16, 12);
    w.value(16, 12);
    w.value(1, 4);         // aspect
    w.value(4, 4);         // 30000/1001
    w.value(0x3FFFF, 18);  // bit rate
    w.value(1, 1);         // marker
    w.value(20, 10);       // vbv buffer
    w.value(0, 1);         // constrained
    w.value(0, 1);         // no intra matrix
    w.value(0, 1);         // no non-intra matrix
}

void pictureHeader(BitWriter& w, int temporalReference, int type)
{
    w.startCode(0x00);
    w.value(static_cast<std::uint32_t>(temporalReference), 10);
    w.value(static_cast<std::uint32_t>(type), 3);
    w.value(0xFFFF, 16);
    if (type == 2) w.bits("0 001"); // full_pel 0, forward_f_code 1
    w.value(0, 1);                  // extra_bit_picture
}

// One intra macroblock whose blocks have only a DC term: luma DC differences in `lumaDiff`.
void intraSlice(BitWriter& w, int lumaSize, std::uint32_t lumaBits)
{
    w.startCode(0x01);
    w.value(1, 5); // quantizer_scale
    w.value(0, 1); // extra_bit_slice
    w.bits("1");   // macroblock_address_increment 1
    w.bits("1");   // macroblock_type: intra
    // First luma block carries the difference; the others repeat the prediction (size 0).
    if (lumaSize == 3) {
        w.bits("101");
        w.value(lumaBits, 3);
    } else {
        w.bits("100");
    }
    w.bits("10"); // EOB
    for (int b = 1; b < 4; ++b) w.bits("100 10");
    for (int b = 0; b < 2; ++b) w.bits("00 10"); // chroma: size 0, EOB
}

} // namespace

TEST_CASE("mpeg video: DC-only intra picture decodes to flat grey")
{
    BitWriter w;
    sequenceHeader(w);
    pictureHeader(w, 0, 1);
    intraSlice(w, 0, 0);
    w.startCode(0xB7);
    MpegVideoDecoder dec;
    dec.feed(w.out);
    dec.finish();
    CHECK(dec.error().empty());
    CHECK(dec.sequence().has_value());
    CHECK_EQ(dec.sequence()->fpsNumerator, 30000);
    CHECK_EQ(dec.sequence()->fpsDenominator, 1001);
    CHECK_EQ(dec.sliceMismatches(), 0u);
    auto p = dec.takePicture();
    CHECK(p.has_value());
    CHECK_EQ(p->type, 'I');
    CHECK_EQ(p->y[0], 128);
    CHECK_EQ(p->y[255], 128);
    CHECK_EQ(p->cb[0], 128);
    CHECK_EQ(p->cr[63], 128);
}

TEST_CASE("mpeg video: DC differences carry to the following blocks")
{
    BitWriter w;
    sequenceHeader(w);
    pictureHeader(w, 0, 1);
    intraSlice(w, 3, 7); // +7: every luma block becomes 135
    w.startCode(0xB7);
    MpegVideoDecoder dec;
    dec.feed(w.out);
    dec.finish();
    CHECK(dec.error().empty());
    auto p = dec.takePicture();
    CHECK(p.has_value());
    CHECK_EQ(p->y[0], 135);
    CHECK_EQ(p->y[15 * 16 + 15], 135);

    std::vector<std::uint8_t> rgba(16 * 16 * 4);
    MpegVideoDecoder::toRgba(*p, rgba, 0x80);
    // Y 135, Cb = Cr = 128: grey of (135-16)*1.164 = 138.5.
    CHECK_EQ(rgba[0], 139);
    CHECK_EQ(rgba[1], 139);
    CHECK_EQ(rgba[2], 139);
    CHECK_EQ(rgba[3], 0x80);
}

TEST_CASE("mpeg video: P picture with a skipped-equivalent zero-vector macroblock copies the reference; display order")
{
    BitWriter w;
    sequenceHeader(w);
    pictureHeader(w, 0, 1);
    intraSlice(w, 3, 7);
    pictureHeader(w, 1, 2);
    w.startCode(0x01);
    w.value(1, 5);
    w.value(0, 1);
    w.bits("1");   // address increment
    w.bits("001"); // macroblock_type: forward motion only (no coded blocks)
    w.bits("1 1"); // motion codes 0, 0
    w.startCode(0xB7);
    MpegVideoDecoder dec;
    dec.feed(w.out);
    dec.finish();
    CHECK(dec.error().empty());
    CHECK_EQ(dec.picturesDecoded(), 2u);
    CHECK_EQ(dec.sliceMismatches(), 0u);
    auto a = dec.takePicture();
    auto b = dec.takePicture();
    CHECK(a.has_value() && b.has_value());
    CHECK_EQ(a->type, 'I');
    CHECK_EQ(b->type, 'P');
    CHECK_EQ(b->y[100], 135);
}

TEST_CASE("mpeg video: corrupt macroblock data is reported, not decoded")
{
    BitWriter w;
    sequenceHeader(w);
    pictureHeader(w, 0, 1);
    w.startCode(0x01);
    w.value(1, 5);
    w.value(0, 1);
    w.bits("1");
    w.bits("00"); // not an I-picture macroblock_type
    w.value(0xFFFF, 16);
    w.startCode(0xB7);
    MpegVideoDecoder dec;
    dec.feed(w.out);
    dec.finish();
    CHECK(!dec.error().empty());
}

TEST_CASE("mpeg video: the game's movies decode without errors (P3FES_SFD_DIR)")
{
    const char* dir = std::getenv("P3FES_SFD_DIR");
    if (!dir) return; // needs the user's own extracted disc
    for (const char* name : {"P3KOEI.SFD", "P3CTOP.SFD"}) {
        std::filesystem::path path = std::filesystem::path(dir) / name;
        std::ifstream f(path, std::ios::binary);
        CHECK(f.good());
        if (!f) continue;
        std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::string err;
        auto video = ProgramStream::collect(data, 0xE0, &err);
        CHECK(err.empty());
        MpegVideoDecoder dec;
        dec.feed(video);
        dec.finish();
        CHECK_EQ(dec.error(), std::string());
        CHECK_EQ(dec.sliceMismatches(), 0u);
        CHECK(dec.picturesDecoded() > 10u);
    }
}
