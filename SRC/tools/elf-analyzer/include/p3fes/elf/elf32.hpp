// Read-only ELF32 little-endian parser for PS2 EE executables (and IOP IRX
// modules, which are also ELF32 LE MIPS). Validates every offset and size
// against the file before exposing it.
#pragma once

#include "p3fes/io/byte_source.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::elf {

inline constexpr std::uint16_t kMachineMips = 8;
inline constexpr std::uint32_t kPtLoad = 1;
inline constexpr std::uint32_t kShtMipsRegInfo = 0x70000006;

struct ElfHeader {
    std::uint16_t type = 0;
    std::uint16_t machine = 0;
    std::uint32_t version = 0;
    std::uint32_t entry = 0;
    std::uint32_t phoff = 0;
    std::uint32_t shoff = 0;
    std::uint32_t flags = 0;
    std::uint16_t ehsize = 0;
    std::uint16_t phentsize = 0;
    std::uint16_t phnum = 0;
    std::uint16_t shentsize = 0;
    std::uint16_t shnum = 0;
    std::uint16_t shstrndx = 0;
};

struct ProgramHeader {
    std::uint32_t type = 0;
    std::uint32_t offset = 0;
    std::uint32_t vaddr = 0;
    std::uint32_t paddr = 0;
    std::uint32_t filesz = 0;
    std::uint32_t memsz = 0;
    std::uint32_t flags = 0;
    std::uint32_t align = 0;
};

struct SectionHeader {
    std::string name;
    std::uint32_t nameOffset = 0;
    std::uint32_t type = 0;
    std::uint32_t flags = 0;
    std::uint32_t addr = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t link = 0;
    std::uint32_t info = 0;
    std::uint32_t addralign = 0;
    std::uint32_t entsize = 0;
};

struct RegInfo {
    std::uint32_t gprMask = 0;
    std::uint32_t cprMask[4] = {};
    std::uint32_t gpValue = 0;
};

class ElfFile {
public:
    // Throws io::FormatError for anything that is not a well-formed ELF32 LE file.
    static ElfFile parse(const io::ByteSource& source);

    [[nodiscard]] const ElfHeader& header() const { return header_; }
    [[nodiscard]] const std::vector<ProgramHeader>& programs() const { return programs_; }
    [[nodiscard]] const std::vector<SectionHeader>& sections() const { return sections_; }
    [[nodiscard]] const std::optional<RegInfo>& regInfo() const { return regInfo_; }
    [[nodiscard]] const std::vector<std::string>& comments() const { return comments_; }
    [[nodiscard]] bool hasSymbolTable() const;

    // Bytes of a PT_LOAD segment's file image (filesz bytes).
    [[nodiscard]] std::vector<std::uint8_t> segmentBytes(const ProgramHeader& ph) const;

    // Loaded image covering vaddr range [base, base+size) of all PT_LOAD
    // segments, zero-filled where only memsz covers. Returns base in *base.
    [[nodiscard]] std::vector<std::uint8_t> loadImage(std::uint32_t* base) const;

private:
    const io::ByteSource* source_ = nullptr;
    ElfHeader header_;
    std::vector<ProgramHeader> programs_;
    std::vector<SectionHeader> sections_;
    std::optional<RegInfo> regInfo_;
    std::vector<std::string> comments_;
};

// XOR of every 32-bit little-endian word of the file (trailing bytes that do
// not fill a word are ignored). Believed to be how PCSX2 computes its "ELF CRC"
// game identifier; that equivalence is unverified.
[[nodiscard]] std::uint32_t xorWordCrc(const io::ByteSource& source);

} // namespace p3fes::elf
