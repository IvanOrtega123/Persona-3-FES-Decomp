#include "../support/iso_builder.hpp"
#include "../support/test_framework.hpp"

#include "p3fes/crypto/sha256.hpp"
#include "p3fes/disc/extractor.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>

using namespace p3fes;
using namespace p3fes::test;
namespace fs = std::filesystem;

namespace {

// Removes the directory it created when the test ends.
struct TempDir {
    fs::path path;
    TempDir()
    {
        std::mt19937_64 rng(static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        path = fs::temp_directory_path() / ("p3fes-test-" + std::to_string(rng()));
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::vector<std::uint8_t> readAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeAll(const fs::path& p, const std::vector<std::uint8_t>& b)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

std::vector<std::uint8_t> fakeElf()
{
    std::vector<std::uint8_t> b(3000, 0x11);
    b[0] = 0x7F;
    b[1] = 'E';
    b[2] = 'L';
    b[3] = 'F';
    return b;
}

fs::path makeDisc(const fs::path& dir)
{
    const auto inner = buildIso({
        IsoNode::dir("BATTLE", {IsoNode::file("TABLE.TBL;1", std::vector<std::uint8_t>(4097, 0x42))}),
        IsoNode::file("SONG.ADX;1", bytesOf("\x80\x00\x00\x24 adx-like test bytes")),
    });
    const auto disc = buildIso({
        IsoNode::file("SYSTEM.CNF;1", bytesOf("BOOT2 = cdrom0:\\SLES_999.99;1\r\nVER = 1.00\r\nVMODE = PAL\r\n")),
        IsoNode::file("SLES_999.99;1", fakeElf()),
        IsoNode::file("TEST.CVM;1", wrapCvm(inner.bytes)),
        IsoNode::dir("LIB", {IsoNode::file("MOD.IRX;1", bytesOf("irx test"))}),
    });
    const fs::path image = dir / "disc.iso";
    writeAll(image, disc.bytes);
    return image;
}

} // namespace

TEST_CASE("extractor: inspect reads structure without writing")
{
    TempDir tmp;
    disc::ExtractOptions o;
    o.image = makeDisc(tmp.path);
    o.outputDir = tmp.path / "out";
    o.mode = disc::ExtractMode::Inspect;
    const auto r = disc::runExtraction(o);
    CHECK_EQ(r.serial, "SLES-99999");
    CHECK(r.region == disc::DiscRegion::Pal);
    CHECK(r.knownTitle.empty());
    CHECK_EQ(r.containers.size(), 1u);
    CHECK_EQ(r.containers[0].fileCount, 2u);
    CHECK_EQ(r.containers[0].directoryCount, 1u);
    CHECK_EQ(r.files.size(), 4u + 2u);
    CHECK(r.files[0].sha256.empty());
    CHECK(!fs::exists(o.outputDir));
}

TEST_CASE("extractor: full extraction writes files, ELF copy and manifests")
{
    TempDir tmp;
    disc::ExtractOptions o;
    o.image = makeDisc(tmp.path);
    o.outputDir = tmp.path / "out";
    const auto imageBefore = readAll(o.image);

    const auto r = disc::runExtraction(o);
    disc::writeManifests(o, r);

    CHECK(readAll(o.outputDir / "cvm/TEST/BATTLE/TABLE.TBL") == std::vector<std::uint8_t>(4097, 0x42));
    CHECK(readAll(o.outputDir / "executable/main.elf") == fakeElf());
    CHECK(readAll(o.outputDir / "disc/SLES_999.99") == fakeElf());
    CHECK(fs::exists(o.outputDir / "disc/LIB/MOD.IRX"));
    CHECK(!fs::exists(o.outputDir / "disc/TEST.CVM")); // container itself not kept by default
    for (const char* m : {"game.json", "files.json", "checksums.json", "formats.json"}) {
        CHECK(fs::file_size(o.outputDir / "manifest" / m) > 0);
    }
    CHECK_EQ(r.bootElfSha256, crypto::Sha256::toHex(crypto::Sha256::of(fakeElf())));

    // Every written file's recorded hash matches its bytes on disk.
    for (const auto& f : r.files) {
        if (!f.output.empty()) {
            CHECK_EQ(crypto::Sha256::toHex(crypto::Sha256::of(readAll(o.outputDir / f.output))), f.sha256);
        }
    }
    CHECK(readAll(o.image) == imageBefore); // input untouched

    for (const auto& entry : fs::recursive_directory_iterator(o.outputDir)) {
        CHECK(entry.path().extension() != ".partial");
    }
}

TEST_CASE("extractor: rerun keeps identical files and refuses to overwrite changed ones")
{
    TempDir tmp;
    disc::ExtractOptions o;
    o.image = makeDisc(tmp.path);
    o.outputDir = tmp.path / "out";
    (void)disc::runExtraction(o);

    const auto again = disc::runExtraction(o);
    CHECK_EQ(again.bytesWritten, 0u);
    // SYSTEM.CNF, SLES_999.99, LIB/MOD.IRX, main.elf, and the two CVM files.
    CHECK_EQ(again.filesSkippedIdentical, 6u);

    writeAll(o.outputDir / "cvm/TEST/SONG.ADX", bytesOf("modified by a user"));
    CHECK_THROWS_AS(disc::runExtraction(o), std::runtime_error);
}

TEST_CASE("extractor: manifest-only mode hashes without writing assets")
{
    TempDir tmp;
    disc::ExtractOptions o;
    o.image = makeDisc(tmp.path);
    o.outputDir = tmp.path / "out";
    o.mode = disc::ExtractMode::ManifestOnly;
    o.hashImage = true;
    const auto r = disc::runExtraction(o);
    disc::writeManifests(o, r);
    CHECK(!fs::exists(o.outputDir / "disc"));
    CHECK(fs::exists(o.outputDir / "manifest/files.json"));
    CHECK_EQ(r.imageSha256, crypto::Sha256::toHex(crypto::Sha256::of(readAll(o.image))));
    for (const auto& f : r.files) {
        CHECK_EQ(f.sha256.size(), 64u); // hashImage also hashes the CVM container
    }
}
