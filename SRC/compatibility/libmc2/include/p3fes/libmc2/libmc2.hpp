// Native replacement for the EE memory card library linked into the game (docs/libmc2-replacement.md).
//
// The game's copy identifies itself as "PsIIlibmc2  3100". On hardware it queues one request at a
// time for a library thread, which runs the card file system on the EE and talks to MC2_S1.IRX
// through DBCMAN sockets; the game polls for completion. Here each request is carried out on a
// FolderCard when the game makes it, and the poll reports it complete at once.
//
// Every entry point reads the guest registers like the function it replaces and writes the same
// result codes. Function names here describe behaviour; they are not the SDK's names.
#pragma once

#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/libmc2/folder_card.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace p3fes::libmc2 {

// Result codes, as the game's libmc2 returns them (all observed in its code).
namespace code {
constexpr std::uint32_t kOk = 0;
constexpr std::uint32_t kNotFound = 0x81010002;
constexpr std::uint32_t kAccess = 0x8101000D;
constexpr std::uint32_t kBusy = 0x81010010;
constexpr std::uint32_t kExists = 0x81010011;     // also the lookup's internal "found"
constexpr std::uint32_t kNoCard = 0x81010013;
constexpr std::uint32_t kInvalid = 0x81010016;
constexpr std::uint32_t kNoSpace = 0x8101001C;
constexpr std::uint32_t kUnformatted = 0x8101002F;
constexpr std::uint32_t kNameTooLong = 0x8101005B;   // a whole path of 0x80 or more characters
constexpr std::uint32_t kIoError = 0x8101006F;
constexpr std::uint32_t kNotInitialized = 0x81018001;
constexpr std::uint32_t kBadPort = 0x81018002;
constexpr std::uint32_t kComponentTooLong = 0x81019002; // a path component of 32 or more characters
constexpr std::uint32_t kNewCard = 0x81019003;    // first information request after insertion
constexpr std::uint32_t kTooDeep = 0x81019004;
} // namespace code

// Request numbers the library stores for its thread and hands back through the poll (observed).
namespace request {
constexpr std::uint32_t kGetInfo = 2, kRead = 5, kWrite = 6, kCreateFile = 7, kMakeDirectory = 0xB, kGetEntry = 0xE;
}

struct Libmc2Config {
    std::optional<std::filesystem::path> slot1; // empty: no card inserted
    std::function<void(const std::string&)> log;
};

class Libmc2 {
public:
    static constexpr std::uint32_t kPortHandle = 1; // Decision: any value; the game only passes it back
    static constexpr std::uint32_t kMaxPath = 0x80;

    explicit Libmc2(Libmc2Config config);

    // Entry points (see docs for the argument layout of each).
    hle::HookOutcome init(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome registerPort(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome getInfo(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome getEntry(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome readFile(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome writeFile(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome createFile(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome makeDirectory(ee::EEState& s, runtime::GuestMemory& m);
    // The library's internal poll: a0 = wait flag (0 waits, 1 does not), a1 = request out,
    // a2 = result out. Returns -1 with nothing pending, otherwise 1 (requests complete at once).
    hle::HookOutcome poll(ee::EEState& s, runtime::GuestMemory& m);

    // For entry points that are bound but not replaced: stops the run with the reason.
    static hle::HookHandler notReplaced(std::string what);

    [[nodiscard]] bool cardInserted() const noexcept { return card_ != nullptr; }
    [[nodiscard]] std::uint32_t pendingRequest() const noexcept { return pending_; }

private:
    // Checks shared by the queued requests, in the library's order. Returns kOk when the request
    // may proceed.
    std::uint32_t admit(const ee::EEState& s, runtime::GuestMemory& m, bool hasPath, std::string* path) const;
    // The card checks every file system request makes first (observed in the library).
    std::uint32_t cardReady() const;
    void complete(ee::EEState& s, std::uint32_t requestNo, std::uint32_t result, const std::string& what);
    static std::uint32_t toCode(CardError e);
    void log(const std::string& line) const;

    Libmc2Config config_;
    std::unique_ptr<FolderCard> card_;
    bool initialized_ = false;
    bool portRegistered_ = false;
    bool newCard_ = true;
    std::uint32_t pending_ = 0;
    std::uint32_t pendingResult_ = 0;
};

} // namespace p3fes::libmc2
