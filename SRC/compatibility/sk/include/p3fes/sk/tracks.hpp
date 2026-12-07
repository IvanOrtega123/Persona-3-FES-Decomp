// SKSOUND's track table and the module-argument counts the Standard Kit modules read
// (docs/sound-replacement.md). Offsets are in SKSOUND.IRX's / SKHSYNTH.IRX's .text.
//
// Fact: SKSOUND keeps `maxtrack` track entries of 0x14 bytes (table pointer 0x1804, count 0x1794;
// default 8, module argument "maxtrack=" 1-16, read at 0x01A8-0x022C). Exports 8, 9 and 10 return
// the count, set word 0 of an entry and read it (index >= count: -0x65). Bits 0-1 of word 0 mark a
// track in use: SKSOUND export 16 and SKHSYNTH's attach search for the first track with both clear.
// SKHSYNTH sizes its per-port tables with export 8 at load, so its ports are SKSOUND's tracks.
//
// Unknown: the other 0x10 bytes of a track entry; only word 0 is modelled.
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
// as a decimal number, the last one wins; a value outside 1-16 falls back to 8 and the module
// prints a complaint, given in `warning`.
inline unsigned countFromModuleArgs(std::string_view args, std::string_view key, std::string_view module,
                                    std::string* warning = nullptr)
{
    constexpr unsigned kDefault = 8;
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
                *warning = std::string(module) + ": invalid " + name + " " + std::to_string(v) + ", set to default=8";
            }
            result = kDefault;
        }
    }
    return result;
}

class Tracks {
public:
    static constexpr std::uint32_t kInUse = 3; // bits 0-1 of word 0

    explicit Tracks(unsigned count) : flags_(count, 0) {}

    [[nodiscard]] unsigned count() const noexcept { return static_cast<unsigned>(flags_.size()); }
    // SKSOUND exports 10 and 9; the caller checks `track < count()`.
    [[nodiscard]] std::uint32_t flags(unsigned track) const { return flags_.at(track); }
    void setFlags(unsigned track, std::uint32_t flags) { flags_.at(track) = flags; }

private:
    std::vector<std::uint32_t> flags_;
};

} // namespace p3fes::sk
