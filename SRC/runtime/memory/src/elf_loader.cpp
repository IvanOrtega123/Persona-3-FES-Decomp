#include "p3fes/runtime/elf_loader.hpp"

#include "p3fes/io/byte_source.hpp"

#include <algorithm>
#include <limits>

namespace p3fes::runtime {

LoadedElf loadElf(GuestMemory& memory, const elf::ElfFile& file)
{
    LoadedElf out;
    out.entry = file.header().entry;
    if (file.regInfo()) {
        out.gp = file.regInfo()->gpValue;
    }

    std::vector<std::vector<std::uint8_t>> images;
    std::vector<SegmentImage> segments;
    std::uint64_t lo = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t hi = 0;
    for (const auto& ph : file.programs()) {
        if (ph.type != elf::kPtLoad) {
            continue;
        }
        if (ph.filesz > ph.memsz) {
            throw io::FormatError("ELF: PT_LOAD segment has filesz > memsz");
        }
        out.segments.push_back({ph.vaddr, ph.filesz, ph.memsz, ph.flags});
        if (ph.memsz == 0) {
            continue;
        }
        lo = std::min<std::uint64_t>(lo, ph.vaddr);
        hi = std::max<std::uint64_t>(hi, static_cast<std::uint64_t>(ph.vaddr) + ph.memsz);
        images.push_back(file.segmentBytes(ph));
    }
    if (hi == 0) {
        throw io::FormatError("ELF: no loadable bytes");
    }
    if (hi > 0x100000000ull) {
        throw io::FormatError("ELF: segment wraps the 32-bit address space");
    }
    if (translate(out.entry).region != Region::Rdram) {
        throw io::FormatError("ELF: entry point is not in guest RDRAM");
    }

    std::size_t img = 0;
    for (const auto& ph : file.programs()) {
        if (ph.type == elf::kPtLoad && ph.memsz != 0) {
            segments.push_back({ph.vaddr, images[img++], ph.memsz});
        }
    }
    loadSegments(memory, segments); // validates all ranges before writing
    out.lowestAddress = static_cast<std::uint32_t>(lo);
    out.highestAddress = static_cast<std::uint32_t>(hi);
    return out;
}

LoadedElf loadElfFile(GuestMemory& memory, const std::filesystem::path& path)
{
    const io::FileSource source(path);
    const auto file = elf::ElfFile::parse(source);
    return loadElf(memory, file);
}

} // namespace p3fes::runtime
