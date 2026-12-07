// p3fes-sfd: decodes the video of a Sofdec SFD movie with the native decoder (engine/video) and
// reports its structure; optionally writes chosen frames as PNG for inspection.
//
//   p3fes-sfd <file.sfd> [--png <dir>] [--every N] [--max N] [--wav <file>]
//
// --wav decodes the ADX audio track (stream 0xC0) and writes it as 48 kHz stereo WAV.
#include "p3fes/video/mpeg_video.hpp"
#include "p3fes/video/program_stream.hpp"
#include "p3fes/sound/adx.hpp"
#include "p3fes/sound/mixer.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {

std::uint32_t crc32(const std::uint8_t* p, std::size_t n, std::uint32_t c = 0xFFFFFFFFu)
{
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            t[i] = v;
        }
        return t;
    }();
    for (std::size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c;
}

void put32(std::vector<std::uint8_t>& v, std::uint32_t x)
{
    v.insert(v.end(), {static_cast<std::uint8_t>(x >> 24), static_cast<std::uint8_t>(x >> 16),
                       static_cast<std::uint8_t>(x >> 8), static_cast<std::uint8_t>(x)});
}

void chunk(std::vector<std::uint8_t>& png, const char* type, const std::vector<std::uint8_t>& data)
{
    put32(png, static_cast<std::uint32_t>(data.size()));
    std::vector<std::uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    png.insert(png.end(), body.begin(), body.end());
    put32(png, crc32(body.data(), body.size()) ^ 0xFFFFFFFFu);
}

// Uncompressed (stored deflate blocks) RGB PNG.
bool writePng(const std::filesystem::path& path, int w, int h, const std::vector<std::uint8_t>& rgba)
{
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(h) * (1 + static_cast<std::size_t>(w) * 3));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = &rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4];
            raw.insert(raw.end(), p, p + 3);
        }
    }
    std::vector<std::uint8_t> z = {0x78, 0x01};
    for (std::size_t off = 0; off < raw.size(); off += 65535) {
        const std::size_t n = std::min<std::size_t>(65535, raw.size() - off);
        z.push_back(off + n == raw.size() ? 1 : 0);
        z.insert(z.end(), {static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(n >> 8),
                           static_cast<std::uint8_t>(~n), static_cast<std::uint8_t>(~n >> 8)});
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(off), raw.begin() + static_cast<std::ptrdiff_t>(off + n));
    }
    std::uint32_t a = 1, b = 0;
    for (std::uint8_t c : raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    put32(z, (b << 16) | a);
    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<std::uint8_t> ihdr;
    put32(ihdr, static_cast<std::uint32_t>(w));
    put32(ihdr, static_cast<std::uint32_t>(h));
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    chunk(png, "IHDR", ihdr);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: p3fes-sfd <file.sfd> [--png <dir>] [--every N] [--max N]\n");
        return 2;
    }
    std::filesystem::path pngDir;
    std::string wavPath;
    int every = 30, max = 1000000;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--png") pngDir = argv[i + 1];
        else if (a == "--every") every = std::max(1, std::atoi(argv[i + 1]));
        else if (a == "--max") max = std::atoi(argv[i + 1]);
        else if (a == "--wav") wavPath = argv[i + 1];
    }
    std::ifstream f(argv[1], std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    p3fes::video::ProgramStream ps(data);
    std::map<int, std::size_t> streams;
    std::vector<std::uint8_t> video;
    p3fes::sound::AdxDecoder adx;
    std::vector<std::int16_t> pcm;
    while (auto pkt = ps.next()) {
        streams[pkt->streamId] += pkt->payload.size();
        if (pkt->streamId == 0xE0) video.insert(video.end(), pkt->payload.begin(), pkt->payload.end());
        if (pkt->streamId == 0xC0) {
            adx.feed(pkt->payload);
            auto part = adx.take();
            pcm.insert(pcm.end(), part.begin(), part.end());
        }
    }
    std::printf("file: %s (%zu bytes), %s program stream\n", argv[1], data.size(), ps.mpeg2() ? "MPEG-2" : "MPEG-1");
    if (!ps.error().empty()) std::printf("demux error: %s\n", ps.error().c_str());
    for (auto [id, n] : streams) std::printf("  stream 0x%02X: %zu bytes\n", id, n);

    if (const auto& h = adx.header()) {
        std::printf("audio: ADX v%u, %u channel(s), %u Hz, %llu frames decoded (%.2f s)%s\n", h->version, h->channels,
                    h->sampleRate, static_cast<unsigned long long>(adx.framesDecoded()),
                    static_cast<double>(adx.framesDecoded()) / h->sampleRate, adx.ended() ? ", end marker seen" : "");
        if (!wavPath.empty()) {
            p3fes::sound::Mixer mixer;
            p3fes::sound::WavWriter wav(wavPath);
            mixer.addSink([&](std::span<const std::int16_t> s) { wav.write(s); });
            auto stream = mixer.open("movie", h->channels, h->sampleRate);
            stream->push(pcm);
            stream->close();
            mixer.advanceTo(static_cast<double>(adx.framesDecoded()) / h->sampleRate);
            std::printf("wav: %s (peak %d)\n", wavPath.c_str(), mixer.peak());
        }
    }
    if (!adx.error().empty()) std::printf("audio error: %s\n", adx.error().c_str());

    if (!pngDir.empty()) std::filesystem::create_directories(pngDir);
    const auto t0 = std::chrono::steady_clock::now();
    p3fes::video::MpegVideoDecoder dec;
    std::map<char, int> types;
    int shown = 0, written = 0;
    std::vector<std::uint8_t> rgba;
    auto drain = [&] {
        while (auto p = dec.takePicture()) {
            ++types[p->type];
            if (!pngDir.empty() && shown % every == 0 && written < max) {
                rgba.resize(static_cast<std::size_t>(p->displayWidth) * static_cast<std::size_t>(p->displayHeight) * 4);
                p3fes::video::MpegVideoDecoder::toRgba(*p, rgba, 0xFF);
                char name[64];
                std::snprintf(name, sizeof name, "frame_%05d.png", shown);
                writePng(pngDir / name, p->displayWidth, p->displayHeight, rgba);
                ++written;
            }
            ++shown;
        }
    };
    constexpr std::size_t kChunk = 2048; // fed in packet-sized pieces, like a player would
    for (std::size_t off = 0; off < video.size() && dec.error().empty(); off += kChunk) {
        dec.feed(std::span<const std::uint8_t>(video).subspan(off, std::min(kChunk, video.size() - off)));
        drain();
    }
    dec.finish();
    drain();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    if (const auto& s = dec.sequence())
        std::printf("video: %dx%d, %s, %d/%d fps\n", s->width, s->height, s->mpeg2 ? "MPEG-2" : "MPEG-1",
                    s->fpsNumerator, s->fpsDenominator);
    std::printf("pictures: %llu decoded, %d shown (I %d, P %d, B %d), %d PNG written\n",
                static_cast<unsigned long long>(dec.picturesDecoded()), shown, types['I'], types['P'], types['B'],
                written);
    std::printf("slice mismatches: %llu\n", static_cast<unsigned long long>(dec.sliceMismatches()));
    std::printf("decode time: %.2f s (%.1f pictures/s)\n", secs, secs > 0 ? shown / secs : 0.0);
    if (!dec.error().empty()) {
        std::printf("error: %s\n", dec.error().c_str());
        return 1;
    }
    return dec.sliceMismatches() == 0 ? 0 : 1;
}
