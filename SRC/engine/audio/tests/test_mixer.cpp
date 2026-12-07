// The 48 kHz mixer: resampling, mixing, stream lifetime, WAV output.
#include "support/test_framework.hpp"

#include "p3fes/sound/mixer.hpp"

#include <cstdio>
#include <filesystem>
#include <vector>

using namespace p3fes::sound;

TEST_CASE("mixer: mono stream at 48 kHz goes to both sides; streams add")
{
    Mixer m;
    std::vector<std::int16_t> got;
    m.addSink([&](std::span<const std::int16_t> s) { got.insert(got.end(), s.begin(), s.end()); });
    auto a = m.open("a", 1, 48000);
    auto b = m.open("b", 2, 48000);
    std::vector<std::int16_t> mono(100, 1000), stereo;
    for (int i = 0; i < 100; ++i) {
        stereo.push_back(100);
        stereo.push_back(-200);
    }
    a->push(mono);
    b->push(stereo);
    m.render(10);
    CHECK_EQ(got.size(), 20u);
    CHECK_EQ(got[0], 1100);
    CHECK_EQ(got[1], 800);
    CHECK_EQ(m.framesRendered(), 10u);
}

TEST_CASE("mixer: a 24 kHz stream lasts twice as long; guest-time clock; clipping")
{
    Mixer m;
    std::vector<std::int16_t> got;
    m.addSink([&](std::span<const std::int16_t> s) { got.insert(got.end(), s.begin(), s.end()); });
    auto s = m.open("slow", 1, 24000);
    std::vector<std::int16_t> pcm(240, 30000);
    s->push(pcm);
    auto loud = m.open("loud", 1, 48000);
    loud->push(pcm);
    m.advanceTo(0.005); // 240 frames
    CHECK_EQ(m.framesRendered(), 240u);
    CHECK_EQ(got[0], 32767); // 60000 clipped
    CHECK_EQ(m.peak(), 32767);
    m.advanceTo(0.004); // never goes back
    CHECK_EQ(m.framesRendered(), 240u);
    m.advanceTo(0.006); // 48 more: loud has run out, slow still plays
    CHECK_EQ(got[2 * 250], 30000);
    CHECK(loud->underruns() > 0);
}

TEST_CASE("mixer: closed and abandoned streams are dropped once drained; volume")
{
    Mixer m;
    auto s = m.open("c", 1, 48000);
    std::vector<std::int16_t> got;
    m.addSink([&](std::span<const std::int16_t> v) { got.insert(got.end(), v.begin(), v.end()); });
    s->setVolume(0.5f, 0.0f);
    std::vector<std::int16_t> pcm(10, 1000);
    s->push(pcm);
    s->close();
    m.render(20);
    CHECK_EQ(got[0], 500);
    CHECK_EQ(got[1], 0);
    CHECK_EQ(m.streams(), 0u);
    auto t = m.open("t", 1, 48000);
    t.reset();
    m.render(1);
    CHECK_EQ(m.streams(), 0u);
}

TEST_CASE("mixer: WAV writer keeps a valid header")
{
    const auto path = (std::filesystem::temp_directory_path() / "p3fes_mixer_test.wav").string();
    {
        WavWriter w(path);
        CHECK(w.ok());
        std::vector<std::int16_t> s(8, 7);
        w.write(s);
    }
    std::FILE* f = std::fopen(path.c_str(), "rb");
    CHECK(f != nullptr);
    std::uint8_t h[48] = {};
    CHECK_EQ(std::fread(h, 1, 48, f), 44u + 4u);
    std::fclose(f);
    CHECK_EQ(h[40], 16); // data size 16 bytes
    CHECK_EQ(h[4], 36 + 16);
    CHECK_EQ(h[22], 2);  // channels
    std::filesystem::remove(path);
}
