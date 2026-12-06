#include "../support/iso_builder.hpp"
#include "../support/test_framework.hpp"

#include "p3fes/disc/cvm.hpp"
#include "p3fes/disc/iso9660.hpp"
#include "p3fes/disc/system_cnf.hpp"

using namespace p3fes;
using namespace p3fes::test;
using disc::Iso9660Image;
using io::FormatError;
using io::MemorySource;

namespace {

BuiltIso sampleIso()
{
    return buildIso({
        IsoNode::file("HELLO.TXT;1", bytesOf("hello, world")),
        IsoNode::file("NOEXT.;1", bytesOf("x")),
        IsoNode::dir("SUB", {IsoNode::file("DATA.BIN;1", std::vector<std::uint8_t>(5000, 0xAB)),
                             IsoNode::dir("DEEP", {IsoNode::file("EMPTY.DAT;1", {})})}),
        IsoNode::file("ZLAST.BIN;1", bytesOf("z")),
    });
}

Iso9660Image openBytes(const MemorySource& src) { return Iso9660Image::open(src); }

} // namespace

TEST_CASE("iso9660: identifiers are normalized and unsafe ones rejected")
{
    using disc::normalizeIdentifier;
    CHECK_EQ(*normalizeIdentifier("SLES_553.54;1"), "SLES_553.54");
    CHECK_EQ(*normalizeIdentifier("ENTRIES.;1"), "ENTRIES");
    CHECK_EQ(*normalizeIdentifier("REPOSI~1.;1"), "REPOSI~1");
    CHECK_EQ(*normalizeIdentifier("LIB31"), "LIB31");
    CHECK(!normalizeIdentifier(""));
    CHECK(!normalizeIdentifier(";1"));
    CHECK(!normalizeIdentifier("..;1"));
    CHECK(!normalizeIdentifier("A/B;1"));
    CHECK(!normalizeIdentifier("A\\B;1"));
    CHECK(!normalizeIdentifier("C:X;1"));
    CHECK(!normalizeIdentifier("CON.TXT;1"));
    CHECK(!normalizeIdentifier("nul"));
    CHECK(!normalizeIdentifier("BAD;X"));
    CHECK(!normalizeIdentifier(std::string("A\x01", 2)));
    CHECK(!normalizeIdentifier("TRAIL ;1"));
}

TEST_CASE("iso9660: parses a well-formed image in pre-order")
{
    const auto built = sampleIso();
    const MemorySource src(built.bytes);
    const auto iso = openBytes(src);
    CHECK_EQ(iso.volume().systemId, "PLAYSTATION");
    CHECK_EQ(iso.volume().volumeId, "TEST_VOLUME");
    CHECK_EQ(iso.volume().blockSize, 2048);

    std::vector<std::string> paths;
    for (const auto& e : iso.entries()) paths.push_back(e.path);
    const std::vector<std::string> expected = {"/HELLO.TXT", "/NOEXT",          "/SUB",
                                               "/SUB/DATA.BIN", "/SUB/DEEP",    "/SUB/DEEP/EMPTY.DAT",
                                               "/ZLAST.BIN"};
    CHECK(paths == expected);

    const auto* hello = iso.find("/hello.txt");
    CHECK(hello != nullptr);
    CHECK_EQ(hello->rawName, "HELLO.TXT;1");
    const auto data = iso.readWholeFile(*hello, 1024);
    CHECK_EQ(std::string(data.begin(), data.end()), "hello, world");
    CHECK_EQ(iso.find("/SUB/DEEP")->depth, 1u);

    const auto* big = iso.find("/SUB/DATA.BIN");
    std::uint8_t tail[8];
    iso.readFile(*big, 4992, tail);
    CHECK_EQ(tail[7], 0xAB);
    CHECK_THROWS_AS(iso.readFile(*big, 4993, tail), io::IoError);
    CHECK_THROWS_AS(iso.readWholeFile(*big, 100), io::IoError);
}

TEST_CASE("iso9660: rejects images too small for descriptors")
{
    const MemorySource src(std::vector<std::uint8_t>(16 * 2048, 0));
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects a missing CD001 identifier")
{
    auto built = sampleIso();
    built.bytes[BuiltIso::kPvdOffset + 1] = 'X';
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects a truncated image")
{
    auto built = sampleIso();
    built.bytes.resize(built.bytes.size() - 2048);
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects both-endian mismatches")
{
    auto built = sampleIso();
    built.bytes[built.recordOffset.at("HELLO.TXT;1") + 2] ^= 0x01; // LE copy of the extent only
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects an extent outside the volume")
{
    auto built = sampleIso();
    putBoth32(built.bytes, built.recordOffset.at("HELLO.TXT;1") + 2, 0x00FFFFFF);
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects a file size past the volume end")
{
    auto built = sampleIso();
    putBoth32(built.bytes, built.recordOffset.at("ZLAST.BIN;1") + 10, 0x7FFFFFFF);
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects a record that overruns its directory")
{
    auto built = sampleIso();
    // SUB holds ".", ".." (68 bytes) and then DATA.BIN; a 100-byte directory cuts DATA.BIN's record.
    putBoth32(built.bytes, built.recordOffset.at("SUB") + 10, 100);
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects a record shorter than the fixed header")
{
    auto built = sampleIso();
    built.bytes[built.recordOffset.at("ZLAST.BIN;1")] = 20;
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects an identifier longer than its record")
{
    auto built = sampleIso();
    built.bytes[built.recordOffset.at("ZLAST.BIN;1") + 32] = 200;
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects directory loops")
{
    auto built = sampleIso();
    // Point SUB/DEEP back at SUB's own extent.
    putBoth32(built.bytes, built.recordOffset.at("SUB/DEEP") + 2, built.lba.at("SUB"));
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects path traversal and reserved names")
{
    for (const char* bad : {"..;1", "CON;1", "A:B;1"}) {
        const auto built = buildIso({IsoNode::file(bad, bytesOf("x"))});
        const MemorySource src(built.bytes);
        CHECK_THROWS_AS(openBytes(src), FormatError);
    }
}

TEST_CASE("iso9660: rejects duplicate names that would collide on disk")
{
    const auto built = buildIso({IsoNode::file("A.BIN;1", bytesOf("1")), IsoNode::file("a.bin;2", bytesOf("2"))});
    const MemorySource src(built.bytes);
    CHECK_THROWS_AS(openBytes(src), FormatError);
}

TEST_CASE("iso9660: rejects unsupported multi-extent and interleaved files")
{
    {
        auto built = sampleIso();
        built.bytes[built.recordOffset.at("HELLO.TXT;1") + 25] = 0x80;
        const MemorySource src(built.bytes);
        CHECK_THROWS_AS(openBytes(src), FormatError);
    }
    {
        auto built = sampleIso();
        built.bytes[built.recordOffset.at("HELLO.TXT;1") + 26] = 1;
        const MemorySource src(built.bytes);
        CHECK_THROWS_AS(openBytes(src), FormatError);
    }
}

TEST_CASE("iso9660: enforces the nesting limit")
{
    IsoNode node = IsoNode::file("LEAF.BIN;1", bytesOf("x"));
    for (int i = 0; i < 6; ++i) node = IsoNode::dir("D" + std::to_string(i), {node});
    const auto built = buildIso({node});
    const MemorySource src(built.bytes);
    disc::IsoLimits limits;
    limits.maxDepth = 3;
    CHECK_THROWS_AS(Iso9660Image::open(src, limits), FormatError);
    CHECK(Iso9660Image::open(src).find("/D5/D4/D3/D2/D1/D0/LEAF.BIN") != nullptr);
}

TEST_CASE("cvm: opens the embedded ISO 9660 image")
{
    const auto cvmBytes = wrapCvm(sampleIso().bytes);
    const MemorySource src(cvmBytes);
    CHECK(disc::CvmArchive::looksLikeCvm(src));
    const auto cvm = disc::CvmArchive::open(src);
    CHECK_EQ(cvm.header().builder, "ROFSROFSBLD Test");
    CHECK(cvm.header().hasZoneSector);
    CHECK_EQ(cvm.header().declaredSize, cvmBytes.size());
    const auto* e = cvm.image().find("/SUB/DATA.BIN");
    CHECK(e != nullptr);
    CHECK_EQ(cvm.image().readWholeFile(*e, 1 << 20)[0], 0xAB);
}

TEST_CASE("cvm: rejects bad magic, size mismatch and scrambled images")
{
    {
        auto b = wrapCvm(sampleIso().bytes);
        b[0] = 'X';
        const MemorySource src(b);
        CHECK(!disc::CvmArchive::looksLikeCvm(src));
        CHECK_THROWS_AS(disc::CvmArchive::open(src), FormatError);
    }
    {
        auto b = wrapCvm(sampleIso().bytes);
        b.push_back(0);
        const MemorySource src(b);
        CHECK_THROWS_AS(disc::CvmArchive::open(src), FormatError);
    }
    {
        auto b = wrapCvm(sampleIso().bytes);
        b[0x1800 + BuiltIso::kPvdOffset + 1] ^= 0x5A; // stands in for a scrambled image
        const MemorySource src(b);
        CHECK_THROWS_AS(disc::CvmArchive::open(src), FormatError);
    }
    {
        const MemorySource src(std::vector<std::uint8_t>{'C', 'V', 'M', 'H'});
        CHECK_THROWS_AS(disc::CvmArchive::open(src), FormatError);
    }
}

TEST_CASE("system.cnf: parses boot path, version and video mode")
{
    const auto cnf = disc::parseSystemCnf("BOOT2 = cdrom0:\\SLES_553.54;1\r\nVER = 1.00\r\nVMODE = PAL\r\n");
    CHECK_EQ(cnf.bootFile, "SLES_553.54");
    CHECK_EQ(cnf.version, "1.00");
    CHECK_EQ(cnf.videoMode, "PAL");
    CHECK_EQ(disc::serialFromBootFile(cnf.bootFile), "SLES-55354");
    CHECK(disc::regionFromSerial(cnf.bootFile) == disc::DiscRegion::Pal);
    CHECK(disc::regionFromSerial("SLUS_216.21") == disc::DiscRegion::NtscU);
    CHECK(disc::regionFromSerial("SLPM_123.45") == disc::DiscRegion::NtscJ);
    CHECK(disc::regionFromSerial("ABCD_000.00") == disc::DiscRegion::Unknown);
    CHECK(disc::lookupRelease("SLES-55354").has_value());
    CHECK(!disc::lookupRelease("SLES-00000").has_value());
}

TEST_CASE("system.cnf: rejects missing or non-disc boot entries")
{
    CHECK_THROWS_AS(disc::parseSystemCnf("VER=1.00\n"), FormatError);
    CHECK_THROWS_AS(disc::parseSystemCnf("BOOT2=host0:A.ELF\n"), FormatError);
    CHECK_THROWS_AS(disc::parseSystemCnf("BOOT2=cdrom0:\\DIR\\A.ELF;1\n"), FormatError);
    CHECK_THROWS_AS(disc::parseSystemCnf("BOOT2=cdrom0:\\;1\n"), FormatError);
}
