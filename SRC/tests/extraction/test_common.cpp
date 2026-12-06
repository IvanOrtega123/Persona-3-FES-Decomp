#include "../support/test_framework.hpp"

#include "p3fes/crypto/sha256.hpp"
#include "p3fes/io/byte_source.hpp"
#include "p3fes/json/json_writer.hpp"

#include <sstream>

using p3fes::crypto::Sha256;

namespace {
std::string hexOf(const std::string& s)
{
    const std::vector<std::uint8_t> b(s.begin(), s.end());
    return Sha256::toHex(Sha256::of(b));
}
} // namespace

TEST_CASE("sha256: FIPS 180-4 example vectors")
{
    CHECK_EQ(hexOf(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK_EQ(hexOf("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_EQ(hexOf("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST_CASE("sha256: one million 'a' fed in uneven chunks")
{
    Sha256 h;
    const std::vector<std::uint8_t> chunk(997, 'a');
    std::size_t left = 1'000'000;
    while (left > 0) {
        const std::size_t n = std::min(left, chunk.size());
        h.update(std::span<const std::uint8_t>(chunk.data(), n));
        left -= n;
    }
    CHECK_EQ(Sha256::toHex(h.finish()),
             "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("byte source: range checks reject overflow and out-of-range reads")
{
    using namespace p3fes::io;
    CHECK(rangeFits(0, 0, 0));
    CHECK(rangeFits(4, 4, 8));
    CHECK(!rangeFits(5, 4, 8));
    CHECK(!rangeFits(~0ull, 2, 8));
    CHECK(!rangeFits(2, ~0ull, 8));

    MemorySource src(std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8});
    std::uint8_t buf[4];
    src.read(4, buf);
    CHECK_EQ(buf[0], 5);
    CHECK_THROWS_AS(src.read(5, buf), IoError);

    SubSource sub(src, 2, 4);
    sub.read(0, buf);
    CHECK_EQ(buf[0], 3);
    CHECK_THROWS_AS(sub.read(1, buf), IoError);
    CHECK_THROWS_AS(SubSource(src, 6, 4), FormatError);
}

TEST_CASE("byte source: endian loads are bounds checked")
{
    using namespace p3fes::io;
    const std::vector<std::uint8_t> b{0x01, 0x02, 0x03, 0x04};
    CHECK_EQ(loadLe32(b, 0), 0x04030201u);
    CHECK_EQ(loadBe32(b, 0), 0x01020304u);
    CHECK_EQ(loadLe16(b, 2), 0x0403u);
    CHECK_THROWS_AS(loadLe32(b, 1), FormatError);
}

TEST_CASE("json: escaping and nesting")
{
    std::ostringstream s;
    p3fes::json::JsonWriter w(s);
    w.beginObject();
    w.key("a").value("q\"\\\n\x01\xE9");
    w.key("list").beginArray().value(1).value(true).null().endArray();
    w.key("empty").beginObject().endObject();
    w.endObject();
    w.finish();
    const std::string out = s.str();
    CHECK(out.find(std::string(1, '\\') + "u0001") != std::string::npos);
    CHECK(out.find(std::string(1, '\\') + "u00e9") != std::string::npos);
    CHECK(out.find("\"q\\\"\\\\\\n") != std::string::npos);
    CHECK(out.find("\"empty\": {}") != std::string::npos);
}

TEST_CASE("json: misuse is detected")
{
    std::ostringstream s;
    p3fes::json::JsonWriter w(s);
    w.beginObject();
    CHECK_THROWS_AS(w.value(1), std::logic_error);
    CHECK_THROWS_AS(w.finish(), std::logic_error);
}
