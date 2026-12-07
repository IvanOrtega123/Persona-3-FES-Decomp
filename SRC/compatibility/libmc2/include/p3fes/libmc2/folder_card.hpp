// A PS2 memory card kept as a host folder (docs/libmc2-replacement.md).
//
// Every directory and file of the card is a directory or file under the root folder; nothing else
// is stored. The model answers the questions the game asks through libmc2 (entry information,
// read, write, create, free space) with the card's rules where they are known:
//
//   * names: at most 31 characters per path component (the card's directory entry holds 32 bytes
//     with the terminator); "." and ".." are refused (Decision: the game never uses them)
//   * directories only directly below the root (libmc2 refuses deeper ones: observed, error 0x9004)
//   * space in 1 KiB clusters: a file takes ceil(size / 1024) clusters, a directory one cluster per
//     two entries counting "." and ".." (Hypothesis from the public PS2 card file system layout)
//
// Not modelled: attributes beyond file/directory (modes are synthesised), creation times separate
// from modification times, per-directory entry limits, the card's case sensitivity on hosts with
// case-insensitive file systems.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::libmc2 {

// The card's time stamp layout (8 bytes), Japan Standard Time, as stored in directory entries.
struct CardTime {
    std::uint8_t second = 0, minute = 0, hour = 0, day = 1, month = 1;
    std::uint16_t year = 2000;
};

enum class CardError { None, NotFound, Exists, Invalid, NameTooLong, NoSpace, IsDirectory, TooDeep, Io };

struct CardEntry {
    bool directory = false;
    std::uint32_t size = 0;
    std::uint16_t mode = 0;
    CardTime created, modified;
    std::string name;
};

class FolderCard {
public:
    static constexpr std::uint32_t kClusterSize = 1024;
    // Allocatable clusters of a formatted 8 MiB card (Hypothesis: PCSX2's folder card superblock).
    static constexpr std::uint32_t kAllocatableClusters = 8135;
    static constexpr std::size_t kMaxName = 31;
    // Modes reported for entries (Decision: the modes the game itself passes when creating them).
    static constexpr std::uint16_t kFileMode = 0x8417;
    static constexpr std::uint16_t kDirectoryMode = 0x8427;

    // The root folder must exist.
    explicit FolderCard(std::filesystem::path root);

    [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }
    [[nodiscard]] std::uint32_t usedClusters() const;
    [[nodiscard]] std::uint32_t freeClusters() const;

    CardError stat(std::string_view path, CardEntry& out) const;
    // size 0 reads to the end of the file; a size past the end is shortened.
    CardError read(std::string_view path, std::uint32_t offset, std::uint32_t size, std::vector<std::uint8_t>& out) const;
    // Extends the file when the data goes past its end.
    CardError write(std::string_view path, std::uint32_t offset, std::span<const std::uint8_t> data);
    // A directory when `directory` is set, otherwise an empty file.
    CardError create(std::string_view path, bool directory);

    static CardTime toCardTime(std::filesystem::file_time_type t);

private:
    CardError resolve(std::string_view path, std::filesystem::path& host, std::size_t* depth = nullptr) const;
    std::filesystem::path root_;
};

} // namespace p3fes::libmc2
