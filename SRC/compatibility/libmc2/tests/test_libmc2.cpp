// Native libmc2 on a host folder card (synthetic data only, temporary folders).
#include "support/test_framework.hpp"

#include "p3fes/libmc2/libmc2.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

using namespace p3fes;
namespace fs = std::filesystem;

namespace {

fs::path freshDir(const char* name)
{
    const auto p = fs::temp_directory_path() / name;
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

constexpr std::uint32_t kStr = 0x00100000, kStr2 = 0x00100100, kBuf = 0x00110000, kOut = 0x00120000, kReq = 0x00120100;

struct Rig {
    runtime::GuestMemory mem;
    ee::EEState s{};
    libmc2::Libmc2 mc;
    explicit Rig(std::optional<fs::path> slot) : mc(libmc2::Libmc2Config{std::move(slot), {}}) {}
    void args(std::initializer_list<std::uint32_t> a)
    {
        unsigned i = 0;
        for (const auto v : a) {
            s.r(i < 4 ? 4 + i : 8 + (i - 4)).setU64(0, v);
            ++i;
        }
    }
    std::uint32_t v0() const { return s.r(2).u32(0); }
    void str(std::uint32_t at, const std::string& t)
    {
        mem.writeBytes(at, std::span(reinterpret_cast<const std::uint8_t*>(t.c_str()), t.size() + 1));
    }
    // Polls and returns {request, result}; checks the poll reported completion.
    std::pair<std::uint32_t, std::uint32_t> poll()
    {
        args({1, kReq, kReq + 4});
        mc.poll(s, mem);
        CHECK_EQ(v0(), 1u);
        return {mem.load32(kReq), mem.load32(kReq + 4)};
    }
    void start()
    {
        mc.init(s, mem);
        mem.store32(kOut + 4, 2);
        mem.store32(kOut + 8, 0);
        args({kOut});
        mc.registerPort(s, mem);
        CHECK_EQ(v0(), libmc2::Libmc2::kPortHandle);
    }
};

} // namespace

TEST_CASE("libmc2: requests before init and with a wrong handle are refused")
{
    Rig r(std::nullopt);
    r.args({1, kOut});
    r.mc.getInfo(r.s, r.mem);
    CHECK_EQ(r.v0(), libmc2::code::kNotInitialized);
    r.start();
    r.args({7, kOut});
    r.mc.getInfo(r.s, r.mem);
    CHECK_EQ(r.v0(), libmc2::code::kBadPort);
    r.args({0, kReq, kReq + 4});
    r.mc.poll(r.s, r.mem);
    CHECK_EQ(r.v0(), 0xFFFFFFFFu); // nothing pending
}

TEST_CASE("libmc2: no card in the slot")
{
    Rig r(std::nullopt);
    r.start();
    r.args({1, kOut});
    r.mc.getInfo(r.s, r.mem);
    CHECK_EQ(r.v0(), 0u);
    const auto [req, res] = r.poll();
    CHECK_EQ(req, libmc2::request::kGetInfo);
    CHECK_EQ(res, libmc2::code::kNoCard);
    CHECK_EQ(r.mem.load32(kOut), 0u);
    r.str(kStr, "/A");
    r.args({1, kStr});
    r.mc.makeDirectory(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kNoCard);
}

TEST_CASE("libmc2: a new card reports itself once, then file requests work")
{
    const auto dir = freshDir("p3fes_libmc2_card");
    Rig r(dir);
    r.start();
    // File requests before the card is acknowledged: no card (observed library behaviour).
    r.str(kStr, "/SAVE");
    r.args({1, kStr});
    r.mc.makeDirectory(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kNoCard);

    r.args({1, kOut});
    r.mc.getInfo(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kNewCard);
    CHECK_EQ(r.mem.load32(kOut), 2u);
    CHECK_EQ(r.mem.load32(kOut + 4), 1u);
    CHECK_EQ(r.mem.load32(kOut + 8), libmc2::FolderCard::kAllocatableClusters - 1u); // root: "." and ".."
    r.args({1, kOut});
    r.mc.getInfo(r.s, r.mem);
    CHECK_EQ(r.poll().second, 0u);

    // Busy while a result is waiting to be collected.
    r.args({1, kStr});
    r.mc.makeDirectory(r.s, r.mem);
    CHECK_EQ(r.v0(), 0u);
    r.args({1, kStr});
    r.mc.makeDirectory(r.s, r.mem);
    CHECK_EQ(r.v0(), libmc2::code::kBusy);
    auto [req, res] = r.poll();
    CHECK_EQ(req, libmc2::request::kMakeDirectory);
    CHECK_EQ(res, 0u);
    CHECK(fs::is_directory(dir / "SAVE"));
    r.args({1, kStr});
    r.mc.makeDirectory(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kExists);
    r.str(kStr2, "/SAVE/SUB");
    r.args({1, kStr2});
    r.mc.makeDirectory(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kTooDeep);

    // Create, write, read back, and the entry information.
    r.str(kStr, "/SAVE/DATA");
    r.args({1, kStr});
    r.mc.createFile(r.s, r.mem);
    CHECK_EQ(r.poll().second, 0u);
    for (std::uint32_t i = 0; i < 3000; ++i) r.mem.store8(kBuf + i, static_cast<std::uint8_t>(i * 7));
    r.args({1, kStr, kBuf, 0, 3000});
    r.mc.writeFile(r.s, r.mem);
    std::tie(req, res) = r.poll();
    CHECK_EQ(req, libmc2::request::kWrite);
    CHECK_EQ(res, 3000u);
    CHECK_EQ(fs::file_size(dir / "SAVE" / "DATA"), 3000u);

    r.mem.fill(kBuf, 3000, 0);
    r.args({1, kStr, kBuf, 1000, 0}); // size 0: to the end
    r.mc.readFile(r.s, r.mem);
    std::tie(req, res) = r.poll();
    CHECK_EQ(req, libmc2::request::kRead);
    CHECK_EQ(res, 2000u);
    CHECK_EQ(r.mem.load8(kBuf), static_cast<std::uint8_t>(1000 * 7));
    r.args({1, kStr, kBuf, 3001, 1});
    r.mc.readFile(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kInvalid);

    r.args({1, kStr, kOut});
    r.mc.getEntry(r.s, r.mem);
    CHECK_EQ(r.poll().second, 0u);
    CHECK_EQ(r.mem.load32(kOut + 0x10), 3000u);
    CHECK_EQ(r.mem.load16(kOut + 0x14), libmc2::FolderCard::kFileMode);
    char name[8] = {};
    for (int i = 0; i < 5; ++i) name[i] = static_cast<char>(r.mem.load8(kOut + 0x18 + i));
    CHECK_EQ(std::string(name), std::string("DATA"));
    CHECK(r.mem.load16(kOut + 6) >= 2024); // modification year, JST, from the host file

    // Free space: root 2 clusters (".", "..", SAVE), SAVE 2 clusters (".", "..", DATA), DATA 3.
    r.args({1, kOut});
    r.mc.getInfo(r.s, r.mem);
    r.poll();
    CHECK_EQ(r.mem.load32(kOut + 8), libmc2::FolderCard::kAllocatableClusters - 7u);

    // Missing entries and directories as files.
    r.str(kStr, "/NOPE");
    r.args({1, kStr, kOut});
    r.mc.getEntry(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kNotFound);
    r.str(kStr, "/SAVE");
    r.args({1, kStr, kBuf, 0, 4});
    r.mc.readFile(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kNotFound);
    r.str(kStr, "/SAVE/MISSING/X");
    r.args({1, kStr});
    r.mc.createFile(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kNotFound);
}

TEST_CASE("libmc2: names are checked before anything touches the host folder")
{
    const auto dir = freshDir("p3fes_libmc2_names");
    Rig r(dir);
    r.start();
    r.args({1, kOut});
    r.mc.getInfo(r.s, r.mem);
    r.poll();
    std::string longPath(0x80, 'A');
    r.str(kStr, "/" + longPath);
    r.args({1, kStr});
    r.mc.createFile(r.s, r.mem);
    CHECK_EQ(r.v0(), libmc2::code::kNameTooLong); // refused when queued: no NUL within 0x80 bytes
    r.str(kStr, "/" + std::string(32, 'B'));
    r.args({1, kStr});
    r.mc.createFile(r.s, r.mem);
    CHECK_EQ(r.poll().second, libmc2::code::kComponentTooLong);
    for (const char* bad : {"/..", "/a/../b", "/x:y", "/back\\slash"}) {
        r.str(kStr, bad);
        r.args({1, kStr});
        r.mc.createFile(r.s, r.mem);
        CHECK_EQ(r.poll().second, libmc2::code::kInvalid);
    }
    CHECK(fs::is_empty(dir));
}
