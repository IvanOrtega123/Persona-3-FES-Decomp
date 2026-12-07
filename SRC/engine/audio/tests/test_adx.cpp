// ADX decoding on hand-made streams.
#include "support/test_framework.hpp"

#include "p3fes/sound/adx.hpp"

#include <cmath>
#include <vector>

using namespace p3fes::sound;

namespace {

// Header (version 3 layout, no loop) for `channels` at `rate`, then `(c)CRI` before the data.
std::vector<std::uint8_t> header(unsigned channels, std::uint32_t rate, std::uint16_t cutoff = 500)
{
    std::vector<std::uint8_t> h(0x2C, 0);
    const std::uint16_t offset = 0x2C - 4;
    h[0] = 0x80;
    h[2] = static_cast<std::uint8_t>(offset >> 8);
    h[3] = static_cast<std::uint8_t>(offset);
    h[4] = 3;
    h[5] = 18;
    h[6] = 4;
    h[7] = static_cast<std::uint8_t>(channels);
    h[8] = static_cast<std::uint8_t>(rate >> 24);
    h[9] = static_cast<std::uint8_t>(rate >> 16);
    h[10] = static_cast<std::uint8_t>(rate >> 8);
    h[11] = static_cast<std::uint8_t>(rate);
    h[0x10] = static_cast<std::uint8_t>(cutoff >> 8);
    h[0x11] = static_cast<std::uint8_t>(cutoff);
    h[0x12] = 3;
    const char* c = "(c)CRI";
    for (int i = 0; i < 6; ++i) h[0x2C - 6 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(c[i]);
    return h;
}

void block(std::vector<std::uint8_t>& s, std::uint16_t scale, std::uint8_t fill)
{
    s.push_back(static_cast<std::uint8_t>(scale >> 8));
    s.push_back(static_cast<std::uint8_t>(scale));
    s.insert(s.end(), 16, fill);
}

} // namespace

TEST_CASE("adx: header fields and refusals")
{
    auto h = header(2, 48000);
    auto p = parseAdxHeader(h);
    CHECK(p.has_value());
    CHECK_EQ(p->channels, 2u);
    CHECK_EQ(p->sampleRate, 48000u);
    CHECK_EQ(p->dataOffset, 0x2Cu);
    CHECK_EQ(p->cutoff, 500u);

    std::string err;
    auto enc = h;
    enc[0x13] = 8;
    CHECK(!parseAdxHeader(enc, &err).has_value());
    CHECK(!err.empty());
    auto noCopyright = h;
    noCopyright[0x2C - 1] = 'X';
    CHECK(!parseAdxHeader(noCopyright).has_value());
    auto type4 = h;
    type4[4] = 4;
    CHECK(!parseAdxHeader(type4).has_value());
}

TEST_CASE("adx: first sample is nibble * scale, high nibble first; prediction follows; footer ends")
{
    auto s = header(1, 48000);
    block(s, 100, 0x1F); // nibbles +1, -1, +1, -1 ...
    block(s, 0x8001, 0); // end marker
    AdxDecoder d;
    // Fed in two pieces to exercise buffering.
    d.feed(std::span<const std::uint8_t>(s).subspan(0, 10));
    CHECK(!d.header().has_value());
    d.feed(std::span<const std::uint8_t>(s).subspan(10));
    CHECK(d.error().empty());
    CHECK(d.ended());
    auto pcm = d.take();
    CHECK_EQ(pcm.size(), 32u);
    CHECK_EQ(pcm[0], 100);
    // Coefficients at 48 kHz, cutoff 500.
    const double a = std::sqrt(2.0) - std::cos(2.0 * 3.14159265358979323846 * 500 / 48000);
    const double b = std::sqrt(2.0) - 1.0;
    const double c = (a - std::sqrt((a + b) * (a - b))) / b;
    const int c1 = static_cast<int>(std::lrint(c * 2.0 * 4096));
    CHECK_EQ(pcm[1], -100 + ((c1 * 100) >> 12));
}

TEST_CASE("adx: stereo blocks are one block per channel, in channel order")
{
    auto s = header(2, 44100);
    block(s, 10, 0x11);  // left +1 each
    block(s, 20, 0xFF);  // right -1 each
    AdxDecoder d;
    d.feed(s);
    auto pcm = d.take();
    CHECK_EQ(pcm.size(), 64u);
    CHECK_EQ(pcm[0], 10);
    CHECK_EQ(pcm[1], -20);
    CHECK(!d.ended());
    CHECK_EQ(d.framesDecoded(), 32u);
}
