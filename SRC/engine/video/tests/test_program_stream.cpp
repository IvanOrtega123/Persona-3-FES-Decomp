// MPEG program stream demultiplexing (ISO/IEC 11172-1 packs and packets).
#include "support/test_framework.hpp"

#include "p3fes/video/program_stream.hpp"

#include <vector>

using namespace p3fes::video;

namespace {

void pack(std::vector<std::uint8_t>& out)
{
    // MPEG-1 pack header: '0010' SCR marker bits, then the mux rate.
    const std::uint8_t h[] = {0, 0, 1, 0xBA, 0x21, 0x00, 0x01, 0x00, 0x01, 0x80, 0x00, 0x01};
    out.insert(out.end(), std::begin(h), std::end(h));
}

void packet(std::vector<std::uint8_t>& out, std::uint8_t id, std::vector<std::uint8_t> header,
            std::vector<std::uint8_t> payload)
{
    const std::size_t len = header.size() + payload.size();
    out.insert(out.end(), {0, 0, 1, id, static_cast<std::uint8_t>(len >> 8), static_cast<std::uint8_t>(len)});
    out.insert(out.end(), header.begin(), header.end());
    out.insert(out.end(), payload.begin(), payload.end());
}

} // namespace

TEST_CASE("program stream: MPEG-1 packets, PTS, padding and private streams skipped")
{
    std::vector<std::uint8_t> s;
    pack(s);
    packet(s, 0xBB, {}, {1, 2, 3});                       // system header
    packet(s, 0xE0, {0xFF, 0xFF, 0x40, 0x20, 0x21, 0x00, 0x01, 0x00, 0x03}, {0xAA, 0xBB}); // stuffing, STD, PTS=1
    packet(s, 0xBE, {}, {0xFF, 0xFF});                    // padding
    packet(s, 0xBF, {}, {9, 9});                          // private stream 2
    packet(s, 0xC0, {0x0F}, {0xCC});                      // no timestamps
    pack(s);
    packet(s, 0xE0, {0x0F}, {0xDD});
    s.insert(s.end(), 7, 0);                              // sector padding

    ProgramStream ps(s);
    auto a = ps.next();
    CHECK(a.has_value());
    CHECK_EQ(a->streamId, 0xE0);
    CHECK(a->pts.has_value());
    CHECK_EQ(*a->pts, 1u);
    CHECK_EQ(a->payload.size(), 2u);
    auto b = ps.next();
    CHECK_EQ(b->streamId, 0xC0);
    CHECK(!b->pts.has_value());
    auto c = ps.next();
    CHECK_EQ(c->payload[0], 0xDD);
    CHECK(!ps.next().has_value());
    CHECK(ps.error().empty());
    CHECK(!ps.mpeg2());

    std::string err;
    auto video = ProgramStream::collect(s, 0xE0, &err);
    CHECK(err.empty());
    CHECK_EQ(video.size(), 3u);
    CHECK_EQ(video[2], 0xDD);
}

TEST_CASE("program stream: MPEG-2 PES header")
{
    std::vector<std::uint8_t> s = {0, 0, 1, 0xBA, 0x44, 0, 4, 0, 4, 1, 0, 0, 3, 0xF8}; // stuffing length 0
    packet(s, 0xE0, {0x81, 0x80, 0x05, 0x21, 0x00, 0x01, 0x00, 0x05}, {0x11, 0x22});
    ProgramStream ps(s);
    auto a = ps.next();
    CHECK(a.has_value());
    CHECK(ps.mpeg2());
    CHECK_EQ(*a->pts, 2u);
    CHECK_EQ(a->payload.size(), 2u);
}

TEST_CASE("program stream: malformed input stops with an error")
{
    std::vector<std::uint8_t> s;
    pack(s);
    s.insert(s.end(), {0, 0, 1, 0xE0, 0x10, 0x00, 0x0F}); // length past the end
    ProgramStream ps(s);
    CHECK(!ps.next().has_value());
    CHECK(!ps.error().empty());

    std::vector<std::uint8_t> junk = {1, 2, 3, 4, 5, 6};
    ProgramStream pj(junk);
    CHECK(!pj.next().has_value());
    CHECK(!pj.error().empty());
}
