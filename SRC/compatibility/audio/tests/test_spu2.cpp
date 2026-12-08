// SPU2 voice engine on synthetic ADPCM data.
#include "support/test_framework.hpp"

#include "p3fes/audio/spu2.hpp"

#include <cstdlib>

using namespace p3fes::audio;

namespace {

// Writes blocks into sound memory through a voice transfer.
void put(Libsd& sd, std::uint32_t at, const std::vector<std::uint8_t>& bytes)
{
    std::vector<std::uint8_t> src(bytes);
    src.resize((src.size() + 63) / 64 * 64, 0);
    std::int32_t r = 0;
    CHECK(!sd.voiceTrans(0, 0, src, at, static_cast<std::uint32_t>(bytes.size()), r));
}

// A block of shift 0, filter 0, all nibbles = n (sample n << 12), with `flags`.
std::vector<std::uint8_t> block(std::uint8_t n, std::uint8_t flags)
{
    std::vector<std::uint8_t> b(16, static_cast<std::uint8_t>(n | (n << 4)));
    b[0] = 0x00;
    b[1] = flags;
    return b;
}

std::vector<std::uint8_t> cat(std::initializer_list<std::vector<std::uint8_t>> parts)
{
    std::vector<std::uint8_t> r;
    for (const auto& p : parts) r.insert(r.end(), p.begin(), p.end());
    return r;
}

void voiceSetup(Libsd& sd, unsigned v, std::uint32_t ssa, std::uint16_t pitch)
{
    CHECK(!sd.setAddr(static_cast<std::uint16_t>((reg::kSsa << 8) | (v << 1)), ssa));
    CHECK(!sd.setParam(static_cast<std::uint16_t>((reg::kPitch << 8) | (v << 1)), pitch));
    CHECK(!sd.setParam(static_cast<std::uint16_t>((reg::kVolL << 8) | (v << 1)), 0x3FFF));
    CHECK(!sd.setParam(static_cast<std::uint16_t>((reg::kVolR << 8) | (v << 1)), 0x3FFF));
    // Attack rate 0 (fastest, linear), decay 0, sustain level 15 (0x8000), release rate 0.
    CHECK(!sd.setParam(static_cast<std::uint16_t>((reg::kAdsr1 << 8) | (v << 1)), 0x000F));
    CHECK(!sd.setParam(static_cast<std::uint16_t>((reg::kAdsr2 << 8) | (v << 1)), 0x0000));
}

} // namespace

TEST_CASE("spu2: ADPCM nibbles are sign-extended, shifted and filtered")
{
    std::uint8_t b[16] = {};
    b[0] = 0x04;           // shift 4, filter 0
    b[2] = 0x7F;           // low nibble first: 0xF (-1), then 0x7
    std::int16_t out[28];
    std::int32_t p1 = 0, p2 = 0;
    Spu2::decodeBlock(b, out, p1, p2);
    CHECK_EQ(out[0], -0x1000 >> 4);
    CHECK_EQ(out[1], 0x7000 >> 4);
    // Filter 1: + previous * 60/64.
    b[0] = 0x10;
    b[2] = 0x00;
    p1 = 640;
    p2 = 0;
    Spu2::decodeBlock(b, out, p1, p2);
    CHECK_EQ(out[0], 600);
}

TEST_CASE("spu2: a keyed-on voice plays its blocks at the pitch and ends at a loop end without repeat")
{
    Libsd sd;
    Spu2 spu(sd);
    put(sd, 0x5000, cat({block(1, 0), block(1, 1)})); // 56 samples of 0x1000, then end
    voiceSetup(sd, 3, 0x5000, 0x1000);                // one sample per output frame
    CHECK(!sd.setSwitch(static_cast<std::uint16_t>(reg::kKon << 8), 1u << 3));
    CHECK_EQ(spu.activeVoices(), 1u);
    std::vector<std::int16_t> out;
    spu.render(20, out);
    CHECK_EQ(out.size(), 40u);
    CHECK(out.back() > 0x0C00); // envelope near full, volumes full
    CHECK_EQ(spu.endx(0), 0u);
    spu.render(60, out);
    CHECK_EQ(spu.endx(0), 1u << 3);
    CHECK_EQ(spu.activeVoices(), 0u);
    std::uint32_t endx = 0;
    CHECK(!sd.getSwitch(static_cast<std::uint16_t>(reg::kEndX << 8), endx));
    CHECK_EQ(endx, 1u << 3);
}

TEST_CASE("spu2: a repeating loop keeps playing; key-off releases it")
{
    Libsd sd;
    Spu2 spu(sd);
    put(sd, 0x6000, cat({block(2, 4), block(2, 3)})); // loop start, then loop end + repeat
    voiceSetup(sd, 0, 0x6000, 0x2000);
    CHECK(!sd.setSwitch(static_cast<std::uint16_t>(reg::kKon << 8), 1));
    std::vector<std::int16_t> out;
    spu.render(500, out);
    CHECK_EQ(spu.activeVoices(), 1u);
    CHECK_EQ(spu.endx(0), 1u);
    CHECK(!sd.setSwitch(static_cast<std::uint16_t>(reg::kKoff << 8), 1));
    spu.render(10, out);
    CHECK_EQ(spu.activeVoices(), 0u); // release rate 0 empties at once
}

TEST_CASE("spu2: dry mix switches and master volume")
{
    Libsd sd;
    Spu2 spu(sd);
    put(sd, 0x7000, cat({block(1, 4), block(1, 3)}));
    voiceSetup(sd, 1, 0x7000, 0x1000);
    CHECK(!sd.setSwitch(static_cast<std::uint16_t>(reg::kVMixL << 8), 0));       // core 0 left off
    CHECK(!sd.setParam(static_cast<std::uint16_t>((reg::kMVolR << 8) | 0x81), 0)); // core 1 right silent
    CHECK(!sd.setSwitch(static_cast<std::uint16_t>(reg::kKon << 8), 2));
    std::vector<std::int16_t> out;
    spu.render(100, out);
    for (std::size_t i = 0; i < out.size(); ++i) CHECK_EQ(out[i], 0);
    std::uint16_t env = 0;
    CHECK(!sd.getParam(static_cast<std::uint16_t>((reg::kEnvX << 8) | (1 << 1)), env));
    CHECK(env > 0x7000);
}
