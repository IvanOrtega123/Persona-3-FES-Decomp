#include "p3fes/elf/elf32.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace p3fes::elf {

using io::FormatError;
using io::loadLe16;
using io::loadLe32;

namespace {
constexpr std::uint32_t kMaxHeaders = 4096;
constexpr std::uint32_t kMaxImageSpan = 64u * 1024u * 1024u; // EE RAM is 32 MiB

void requireInFile(const io::ByteSource& src, std::uint64_t off, std::uint64_t len, const char* what)
{
    if (!io::rangeFits(off, len, src.size())) {
        throw FormatError(std::string("ELF: ") + what + " lies outside the file");
    }
}
} // namespace

ElfFile ElfFile::parse(const io::ByteSource& source)
{
    ElfFile f;
    f.source_ = &source;
    requireInFile(source, 0, 52, "ELF header");
    const auto eh = source.readVector(0, 52);
    if (std::memcmp(eh.data(), "\x7f" "ELF", 4) != 0) {
        throw FormatError("ELF: bad magic");
    }
    if (eh[4] != 1) {
        throw FormatError("ELF: not ELFCLASS32");
    }
    if (eh[5] != 1) {
        throw FormatError("ELF: not little-endian");
    }
    if (eh[6] != 1) {
        throw FormatError("ELF: unsupported ident version");
    }
    ElfHeader& h = f.header_;
    h.type = loadLe16(eh, 16);
    h.machine = loadLe16(eh, 18);
    h.version = loadLe32(eh, 20);
    h.entry = loadLe32(eh, 24);
    h.phoff = loadLe32(eh, 28);
    h.shoff = loadLe32(eh, 32);
    h.flags = loadLe32(eh, 36);
    h.ehsize = loadLe16(eh, 40);
    h.phentsize = loadLe16(eh, 42);
    h.phnum = loadLe16(eh, 44);
    h.shentsize = loadLe16(eh, 46);
    h.shnum = loadLe16(eh, 48);
    h.shstrndx = loadLe16(eh, 50);
    if (h.machine != kMachineMips) {
        throw FormatError("ELF: machine is not MIPS");
    }
    if (h.ehsize < 52) {
        throw FormatError("ELF: header size too small");
    }

    if (h.phnum > 0) {
        if (h.phentsize < 32 || h.phnum > kMaxHeaders) {
            throw FormatError("ELF: bad program header table geometry");
        }
        requireInFile(source, h.phoff, static_cast<std::uint64_t>(h.phentsize) * h.phnum,
                      "program header table");
        for (std::uint32_t i = 0; i < h.phnum; ++i) {
            const auto b = source.readVector(h.phoff + static_cast<std::uint64_t>(i) * h.phentsize, 32);
            ProgramHeader p;
            p.type = loadLe32(b, 0);
            p.offset = loadLe32(b, 4);
            p.vaddr = loadLe32(b, 8);
            p.paddr = loadLe32(b, 12);
            p.filesz = loadLe32(b, 16);
            p.memsz = loadLe32(b, 20);
            p.flags = loadLe32(b, 24);
            p.align = loadLe32(b, 28);
            if (p.type == kPtLoad) {
                requireInFile(source, p.offset, p.filesz, "PT_LOAD segment");
                if (p.filesz > p.memsz) {
                    throw FormatError("ELF: segment filesz exceeds memsz");
                }
                if (static_cast<std::uint64_t>(p.vaddr) + p.memsz > 0x1'0000'0000ull) {
                    throw FormatError("ELF: segment wraps the 32-bit address space");
                }
            }
            f.programs_.push_back(p);
        }
    }

    if (h.shnum > 0) {
        if (h.shentsize < 40 || h.shnum > kMaxHeaders) {
            throw FormatError("ELF: bad section header table geometry");
        }
        requireInFile(source, h.shoff, static_cast<std::uint64_t>(h.shentsize) * h.shnum,
                      "section header table");
        for (std::uint32_t i = 0; i < h.shnum; ++i) {
            const auto b = source.readVector(h.shoff + static_cast<std::uint64_t>(i) * h.shentsize, 40);
            SectionHeader s;
            s.nameOffset = loadLe32(b, 0);
            s.type = loadLe32(b, 4);
            s.flags = loadLe32(b, 8);
            s.addr = loadLe32(b, 12);
            s.offset = loadLe32(b, 16);
            s.size = loadLe32(b, 20);
            s.link = loadLe32(b, 24);
            s.info = loadLe32(b, 28);
            s.addralign = loadLe32(b, 32);
            s.entsize = loadLe32(b, 36);
            const bool hasFileData = s.type != 0 && s.type != 8; // SHT_NULL, SHT_NOBITS
            if (hasFileData) {
                requireInFile(source, s.offset, s.size, "section data");
            }
            f.sections_.push_back(s);
        }
        if (h.shstrndx >= f.sections_.size()) {
            throw FormatError("ELF: section name table index out of range");
        }
        const auto& strSec = f.sections_[h.shstrndx];
        const auto names = source.readVector(strSec.offset, strSec.size);
        for (auto& s : f.sections_) {
            if (s.nameOffset >= names.size()) {
                if (s.nameOffset != 0 || !names.empty()) {
                    throw FormatError("ELF: section name offset out of range");
                }
                continue;
            }
            const auto begin = names.begin() + s.nameOffset;
            const auto end = std::find(begin, names.end(), std::uint8_t{0});
            if (end == names.end()) {
                throw FormatError("ELF: unterminated section name");
            }
            s.name.assign(begin, end);
        }
        for (const auto& s : f.sections_) {
            if (s.type == kShtMipsRegInfo && s.size >= 24) {
                const auto b = source.readVector(s.offset, 24);
                RegInfo r;
                r.gprMask = loadLe32(b, 0);
                for (int k = 0; k < 4; ++k) {
                    r.cprMask[k] = loadLe32(b, 4 + 4 * static_cast<std::size_t>(k));
                }
                r.gpValue = loadLe32(b, 20);
                f.regInfo_ = r;
            } else if (s.name == ".comment" && s.size > 0 && s.size <= 64 * 1024) {
                const auto b = source.readVector(s.offset, s.size);
                std::string cur;
                for (const auto c : b) {
                    if (c == 0) {
                        if (!cur.empty()) {
                            f.comments_.push_back(cur);
                        }
                        cur.clear();
                    } else {
                        cur.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '?');
                    }
                }
                if (!cur.empty()) {
                    f.comments_.push_back(cur);
                }
            }
        }
    }
    return f;
}

bool ElfFile::hasSymbolTable() const
{
    return std::any_of(sections_.begin(), sections_.end(),
                       [](const SectionHeader& s) { return s.type == 2 || s.type == 11; });
}

std::vector<std::uint8_t> ElfFile::segmentBytes(const ProgramHeader& ph) const
{
    return source_->readVector(ph.offset, ph.filesz);
}

std::vector<std::uint8_t> ElfFile::loadImage(std::uint32_t* base) const
{
    std::uint64_t lo = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t hi = 0;
    for (const auto& p : programs_) {
        if (p.type == kPtLoad && p.memsz > 0) {
            lo = std::min<std::uint64_t>(lo, p.vaddr);
            hi = std::max<std::uint64_t>(hi, static_cast<std::uint64_t>(p.vaddr) + p.memsz);
        }
    }
    if (hi == 0) {
        throw FormatError("ELF: no loadable segment");
    }
    if (hi - lo > kMaxImageSpan) {
        throw FormatError("ELF: loadable span exceeds the EE address range this tool accepts");
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(hi - lo), 0);
    for (const auto& p : programs_) {
        if (p.type == kPtLoad && p.filesz > 0) {
            source_->read(p.offset, std::span<std::uint8_t>(image.data() + (p.vaddr - lo), p.filesz));
        }
    }
    *base = static_cast<std::uint32_t>(lo);
    return image;
}

std::uint32_t xorWordCrc(const io::ByteSource& source)
{
    std::uint32_t crc = 0;
    std::vector<std::uint8_t> buf(1u << 20);
    const std::uint64_t words = source.size() / 4;
    std::uint64_t done = 0;
    while (done < words) {
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size() / 4, words - done));
        source.read(done * 4, std::span<std::uint8_t>(buf.data(), n * 4));
        for (std::size_t i = 0; i < n; ++i) {
            crc ^= loadLe32(buf, i * 4);
        }
        done += n;
    }
    return crc;
}

} // namespace p3fes::elf
