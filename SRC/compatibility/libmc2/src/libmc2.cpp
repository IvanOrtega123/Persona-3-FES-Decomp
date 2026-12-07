#include "p3fes/libmc2/libmc2.hpp"

#include <array>
#include <cstdio>
#include <vector>

namespace p3fes::libmc2 {

using hle::argument;
using hle::HookOutcome;
using hle::setResult;

namespace {

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

// Reads a NUL-terminated guest string of at most `limit` bytes; sets `tooLong` when no NUL was
// found within the limit.
std::string guestString(runtime::GuestMemory& m, std::uint32_t addr, std::uint32_t limit, bool& tooLong)
{
    std::string s;
    tooLong = true;
    for (std::uint32_t i = 0; i < limit; ++i) {
        const auto c = static_cast<char>(m.load8(addr + i));
        if (c == '\0') {
            tooLong = false;
            break;
        }
        s.push_back(c);
    }
    return s;
}

void storeTime(runtime::GuestMemory& m, std::uint32_t addr, const CardTime& t)
{
    const std::array<std::uint8_t, 8> b{0, t.second, t.minute, t.hour, t.day, t.month,
                                        static_cast<std::uint8_t>(t.year & 0xFF), static_cast<std::uint8_t>(t.year >> 8)};
    m.writeBytes(addr, b);
}

} // namespace

Libmc2::Libmc2(Libmc2Config config) : config_(std::move(config))
{
    if (config_.slot1) card_ = std::make_unique<FolderCard>(*config_.slot1);
}

void Libmc2::log(const std::string& line) const
{
    if (config_.log) config_.log("libmc2: " + line);
}

hle::HookHandler Libmc2::notReplaced(std::string what)
{
    return [what = std::move(what)](ee::EEState&, runtime::GuestMemory&) {
        return HookOutcome::stop("libmc2 entry point not replaced: " + what);
    };
}

std::uint32_t Libmc2::toCode(CardError e)
{
    switch (e) {
    case CardError::None: return code::kOk;
    case CardError::NotFound: return code::kNotFound;
    case CardError::Exists: return code::kExists;
    case CardError::Invalid: return code::kInvalid;
    case CardError::NameTooLong: return code::kComponentTooLong;
    case CardError::NoSpace: return code::kNoSpace;
    case CardError::IsDirectory: return code::kNotFound; // observed: reading or writing a directory
    case CardError::TooDeep: return code::kTooDeep;
    case CardError::Io: return code::kIoError;
    }
    return code::kIoError;
}

hle::HookOutcome Libmc2::init(ee::EEState& s, runtime::GuestMemory&)
{
    // The original ends a running instance first and then starts again; with nothing to stop
    // here, both cases just mark the library started.
    initialized_ = true;
    log(std::string("init, card in slot 1: ") + (card_ ? card_->root().string() : "none"));
    setResult(s, code::kOk);
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::registerPort(ee::EEState& s, runtime::GuestMemory& m)
{
    if (!initialized_) {
        setResult(s, code::kNotInitialized);
        return HookOutcome::returned();
    }
    const std::uint32_t desc = argument(s, 0);
    const std::uint32_t type = m.load32(desc + 4);
    const std::uint32_t slot = m.load32(desc + 8);
    if (type - 2 >= 2 || slot != 0) {
        setResult(s, code::kInvalid);
        return HookOutcome::returned();
    }
    if (portRegistered_) return HookOutcome::stop("libmc2: a second port registration is not reverse-engineered");
    if (type != 2) return HookOutcome::stop("libmc2: port type " + std::to_string(type) + " is not reverse-engineered");
    portRegistered_ = true;
    log("port registered (type " + std::to_string(type) + ") -> handle " + std::to_string(kPortHandle));
    setResult(s, kPortHandle);
    return HookOutcome::returned();
}

std::uint32_t Libmc2::admit(const ee::EEState& s, runtime::GuestMemory& m, bool hasPath, std::string* path) const
{
    if (!initialized_) return code::kNotInitialized;
    if (!portRegistered_ || argument(s, 0) != kPortHandle) return code::kBadPort;
    if (hasPath) {
        bool tooLong = false;
        *path = guestString(m, argument(s, 1), kMaxPath, tooLong);
        if (tooLong) return code::kNameTooLong;
    }
    if (pending_ != 0) return code::kBusy;
    return code::kOk;
}

std::uint32_t Libmc2::cardReady() const
{
    if (!card_ || newCard_) return code::kNoCard; // observed: until the new card is acknowledged
    return code::kOk;
}

void Libmc2::complete(ee::EEState& s, std::uint32_t requestNo, std::uint32_t result, const std::string& what)
{
    pending_ = requestNo;
    pendingResult_ = result;
    log(what + " -> " + hex(result));
    setResult(s, code::kOk);
}

hle::HookOutcome Libmc2::getInfo(ee::EEState& s, runtime::GuestMemory& m)
{
    if (const auto r = admit(s, m, false, nullptr); r != code::kOk) {
        setResult(s, r);
        return HookOutcome::returned();
    }
    const std::uint32_t info = argument(s, 1);
    std::uint32_t result = code::kOk;
    if (!card_) {
        if (info != 0) {
            m.store32(info, 0);
            m.store32(info + 4, 0);
            m.store32(info + 8, 0);
        }
        result = code::kNoCard;
    } else {
        if (info != 0) {
            m.store32(info, 2);     // PS2 card
            m.store32(info + 4, 1); // formatted: a folder card always is
            m.store32(info + 8, card_->freeClusters());
        }
        result = newCard_ ? code::kNewCard : code::kOk;
        newCard_ = false;
    }
    complete(s, request::kGetInfo, result, "get info");
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::getEntry(ee::EEState& s, runtime::GuestMemory& m)
{
    std::string path;
    if (const auto r = admit(s, m, true, &path); r != code::kOk) {
        setResult(s, r);
        return HookOutcome::returned();
    }
    const std::uint32_t out = argument(s, 2);
    std::uint32_t result = cardReady();
    CardEntry e;
    if (result == code::kOk) result = toCode(card_->stat(path, e));
    if (result == code::kOk && out != 0) {
        storeTime(m, out, e.created);
        storeTime(m, out + 8, e.modified);
        m.store32(out + 0x10, e.size);
        m.store16(out + 0x14, e.mode);
        std::vector<std::uint8_t> name(e.name.begin(), e.name.end());
        name.push_back(0);
        m.writeBytes(out + 0x18, name);
    }
    complete(s, request::kGetEntry, result, "get entry " + path);
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::readFile(ee::EEState& s, runtime::GuestMemory& m)
{
    std::string path;
    if (const auto r = admit(s, m, true, &path); r != code::kOk) {
        setResult(s, r);
        return HookOutcome::returned();
    }
    const std::uint32_t buffer = argument(s, 2), offset = argument(s, 3), size = argument(s, 4);
    std::uint32_t result = cardReady();
    std::vector<std::uint8_t> data;
    if (result == code::kOk) result = toCode(card_->read(path, offset, size, data));
    if (result == code::kOk) {
        m.writeBytes(buffer, data);
        result = static_cast<std::uint32_t>(data.size()); // the byte count (observed)
    }
    complete(s, request::kRead, result, "read " + path + " @" + std::to_string(offset) + " +" + std::to_string(size));
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::writeFile(ee::EEState& s, runtime::GuestMemory& m)
{
    std::string path;
    if (const auto r = admit(s, m, true, &path); r != code::kOk) {
        setResult(s, r);
        return HookOutcome::returned();
    }
    const std::uint32_t buffer = argument(s, 2), offset = argument(s, 3), size = argument(s, 4);
    std::uint32_t result = cardReady();
    if (result == code::kOk) {
        std::vector<std::uint8_t> data(size);
        m.readBytes(buffer, data);
        result = toCode(card_->write(path, offset, data));
        if (result == code::kOk) result = size; // the byte count (Hypothesis, as for reads)
    }
    complete(s, request::kWrite, result, "write " + path + " @" + std::to_string(offset) + " +" + std::to_string(size));
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::createFile(ee::EEState& s, runtime::GuestMemory& m)
{
    std::string path;
    if (const auto r = admit(s, m, true, &path); r != code::kOk) {
        setResult(s, r);
        return HookOutcome::returned();
    }
    std::uint32_t result = cardReady();
    if (result == code::kOk) result = toCode(card_->create(path, false));
    complete(s, request::kCreateFile, result, "create file " + path);
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::makeDirectory(ee::EEState& s, runtime::GuestMemory& m)
{
    std::string path;
    if (const auto r = admit(s, m, true, &path); r != code::kOk) {
        setResult(s, r);
        return HookOutcome::returned();
    }
    std::uint32_t result = cardReady();
    if (result == code::kOk) result = toCode(card_->create(path, true));
    complete(s, request::kMakeDirectory, result, "make directory " + path);
    return HookOutcome::returned();
}

hle::HookOutcome Libmc2::poll(ee::EEState& s, runtime::GuestMemory& m)
{
    const std::uint32_t requestOut = argument(s, 1), resultOut = argument(s, 2);
    if (pending_ == 0) {
        setResult(s, 0xFFFFFFFFu);
        return HookOutcome::returned();
    }
    if (requestOut != 0) m.store32(requestOut, pending_);
    if (resultOut != 0) m.store32(resultOut, pendingResult_);
    pending_ = 0;
    setResult(s, 1);
    return HookOutcome::returned();
}

} // namespace p3fes::libmc2
