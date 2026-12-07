// SKSOUND's track table and the module-argument counts the Standard Kit modules read
// (docs/sound-replacement.md). Offsets are in SKSOUND.IRX's / SKHSYNTH.IRX's .text.
//
// Fact: SKSOUND keeps `maxtrack` track entries of 0x14 bytes (table pointer 0x1804, count 0x1794;
// default 8, module argument "maxtrack=" 1-16, read at 0x01A8-0x022C). Exports 8, 9 and 10 return
// the count, set word 0 of an entry and read it (index >= count: -0x65). Bits 0-1 of word 0 mark a
// track in use: SKSOUND export 16 and SKHSYNTH's attach search for the first track with both clear.
// SKHSYNTH sizes its per-port tables with export 8 at load, so its ports are SKSOUND's tracks.
//
// Export 11 (0x08B4) sets words +4 and +8; SKSESQ's attach stores the sequence slot and 0xA there.
//
// Unknown: what words +4 and +8 mean, and words +0xC and +0x10.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::sk {

// A count module argument as SKSOUND ("maxtrack=") and SKHSYNTH ("maxentry=") read it: the module
// arguments are NUL-separated (argv[1..]); each one starting with `key` followed by a digit is read
// as a decimal number, the last one wins; a value outside 1-16 falls back to `fallback` (the
// module's default: 8 in SKSOUND and SKHSYNTH, 4 in SKSESQ) and the module prints a complaint,
// given in `warning`.
inline unsigned countFromModuleArgs(std::string_view args, std::string_view key, std::string_view module,
                                    unsigned fallback = 8, std::string* warning = nullptr)
{
    const unsigned kDefault = fallback;
    unsigned result = kDefault;
    std::size_t pos = 0;
    while (pos < args.size()) {
        std::size_t end = args.find('\0', pos);
        if (end == std::string_view::npos) end = args.size();
        const std::string arg(args.substr(pos, end - pos));
        pos = end + 1;
        if (arg.size() <= key.size() || arg.compare(0, key.size(), key) != 0) continue;
        if (!std::isdigit(static_cast<unsigned char>(arg[key.size()]))) continue;
        const long v = std::strtol(arg.c_str() + key.size(), nullptr, 10);
        if (v >= 1 && v <= 16) {
            result = static_cast<unsigned>(v);
        } else {
            if (warning) {
                std::string name(key.substr(0, key.size() - 1));
                *warning = std::string(module) + ": invalid " + name + " " + std::to_string(v) + ", set to default=" + std::to_string(kDefault);
            }
            result = kDefault;
        }
    }
    return result;
}

class Tracks {
public:
    static constexpr std::uint32_t kInUse = 3; // bits 0-1 of word 0

    struct Entry {
        std::uint32_t flags = 0, word4 = 0, word8 = 0;
    };

    explicit Tracks(unsigned count) : entries_(count) {}

    [[nodiscard]] unsigned count() const noexcept { return static_cast<unsigned>(entries_.size()); }
    // SKSOUND exports 10, 9 and 11; the caller checks `track < count()`.
    [[nodiscard]] std::uint32_t flags(unsigned track) const { return entries_.at(track).flags; }
    void setFlags(unsigned track, std::uint32_t flags) { entries_.at(track).flags = flags; }
    void setWords(unsigned track, std::uint32_t word4, std::uint32_t word8)
    {
        entries_.at(track).word4 = word4;
        entries_.at(track).word8 = word8;
    }
    [[nodiscard]] const Entry& entry(unsigned track) const { return entries_.at(track); }
    // Export 16 (0x07E8): the first track whose flags & 3 are 0, or count() when none is.
    [[nodiscard]] unsigned firstFree() const noexcept
    {
        unsigned t = 0;
        while (t < count() && (entries_[t].flags & kInUse) != 0) ++t;
        return t;
    }

private:
    std::vector<Entry> entries_;
};

} // namespace p3fes::sk
