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

#include "p3fes/iop/disc_sectors.hpp"

TEST_CASE("extractor: the sector map rebuilds every sector of the image, CVM structures included")
{
    TempDir tmp;
    disc::ExtractOptions o;
    o.image = makeDisc(tmp.path);
    o.outputDir = tmp.path / "out";
    o.mode = disc::ExtractMode::Full;
    disc::runExtraction(o);
    CHECK(fs::exists(o.outputDir / "sectors" / "disc.map"));
    std::string why;
    const auto sectors = iop::DiscSectors::open(o.outputDir, why);
    CHECK(sectors.has_value());
    const auto image = readAll(o.image);
    CHECK_EQ(sectors->sectors(), (image.size() + 2047) / 2048);
    std::vector<std::uint8_t> got(2048), want(2048);
    bool same = true;
    for (std::uint64_t s = 0; s < sectors->sectors(); ++s) {
        CHECK(!sectors->read(s, 1, got).has_value());
        std::fill(want.begin(), want.end(), std::uint8_t{0});
        const auto n = std::min<std::size_t>(2048, image.size() - s * 2048);
        std::copy_n(image.begin() + static_cast<std::ptrdiff_t>(s * 2048), n, want.begin());
        same = same && got == want;
    }
    CHECK(same);
    CHECK(sectors->read(sectors->sectors(), 1, got).has_value()); // past the end
    const auto* cvm = sectors->find("\\test.cvm;1");
    CHECK(cvm != nullptr);
    CHECK_EQ(cvm->rawName, std::string("TEST.CVM;1"));
    // A second run keeps the identical map.
    disc::runExtraction(o);
}

#include "p3fes/iop/cdvd_disc.hpp"
#include "p3fes/iop/servers.hpp"
#include "p3fes/runtime/guest_memory.hpp"

TEST_CASE("cdvd servers: search file and sceCdRead serve the disc from the sector map")
{
    TempDir tmp;
    disc::ExtractOptions o;
    o.image = makeDisc(tmp.path);
    o.outputDir = tmp.path / "out";
    disc::runExtraction(o);
    std::string why;
    const auto sectors = iop::DiscSectors::open(o.outputDir, why);
    CHECK(sectors.has_value());
    const auto image = readAll(o.image);
    runtime::GuestMemory mem;

    // sceCdSearchFile: 0x12C-byte request, name at +0x24, sceCdlFILE copied to the EE at +0x124.
    iop::CdSearchFileServer search(&*sectors);
    const std::string name = "\\SLES_999.99;1";
    mem.writeBytes(0x100000 + 0x24, std::span(reinterpret_cast<const std::uint8_t*>(name.c_str()), name.size() + 1));
    mem.store32(0x100000 + 0x124, 0x101000);
    mem.store32(0x100000 + 0x128, 0);
    const iop::RpcCall sf{iop::kServerCdSearchFile, 0, 0x100000, 0x12C, 0x102000, 4, 0};
    CHECK(search.call(mem, sf).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x102000), 1u);
    const std::uint32_t lsn = mem.load32(0x101000);
    CHECK_EQ(mem.load32(0x101004), static_cast<std::uint32_t>(fakeElf().size()));

    // sceCdRead of that file: 24-byte packet {lbn, count, buf, mode, align record, read position}.
    iop::CdNCmdServer ncmd(&*sectors);
    mem.store32(0x110000 + 0x00, lsn);
    mem.store32(0x110000 + 0x04, 2);
    mem.store32(0x110000 + 0x08, 0x120000);
    mem.store32(0x110000 + 0x0C, 0);
    mem.store32(0x110000 + 0x10, 0x111000);
    mem.store32(0x110000 + 0x14, 0x111100);
    mem.store32(0x111000, 0xFFFFFFFF);
    mem.store32(0x111004, 0xFFFFFFFF);
    const iop::RpcCall rd{iop::kServerCdNCmd, 1, 0x110000, 24, 0, 0, 0};
    CHECK(ncmd.call(mem, rd).status == iop::RpcStatus::Done);
    bool same = true;
    for (std::uint32_t i = 0; i < 4096; ++i) same = same && mem.load8(0x120000 + i) == image[lsn * 2048 + i];
    CHECK(same);
    CHECK_EQ(mem.load32(0x111000), 0u); // nothing left for the EE to align
    CHECK_EQ(mem.load32(0x111004), 0u);
    CHECK_EQ(mem.load32(0x111100), 4096u);
    CHECK_EQ(ncmd.sectorsRead(), 2u);

    // Disk ready answers complete; other data patterns and other commands stop.
    const iop::RpcCall ready{iop::kServerCdNCmd, 0xE, 0, 0, 0x112000, 4, 0};
    CHECK(ncmd.call(mem, ready).status == iop::RpcStatus::Done);
    CHECK_EQ(mem.load32(0x112000), 2u);
    mem.store32(0x110000 + 0x0C, 1u << 16);
    CHECK(ncmd.call(mem, rd).status == iop::RpcStatus::Unimplemented);
    const iop::RpcCall stop{iop::kServerCdNCmd, 7, 0, 0, 0, 0, 0};
    CHECK(ncmd.call(mem, stop).status == iop::RpcStatus::Unimplemented);
    // A read past the end of the disc stops instead of returning garbage.
    mem.store32(0x110000 + 0x0C, 0);
    mem.store32(0x110000 + 0x00, static_cast<std::uint32_t>(sectors->sectors()));
    CHECK(ncmd.call(mem, rd).status == iop::RpcStatus::Unimplemented);
}
