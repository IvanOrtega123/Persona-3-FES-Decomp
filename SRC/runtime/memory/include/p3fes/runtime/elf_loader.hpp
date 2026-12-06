// Loads a PS2 EE ELF executable's PT_LOAD segments into GuestMemory.
//
// Lives in its own target (p3fes_guest_elf_loader) because it uses the ELF32
// parser from tools/elf-analyzer; p3fes_guest_memory itself stays free of any
// tools/ dependency. See docs/guest-memory.md section 5.
#pragma once

#include "p3fes/elf/elf32.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace p3fes::runtime {

struct LoadedSegment {
    std::uint32_t vaddr = 0;
    std::uint32_t filesz = 0;
    std::uint32_t memsz = 0;
    std::uint32_t flags = 0; // ELF p_flags (PF_X=1, PF_W=2, PF_R=4)
};

struct LoadedElf {
    std::uint32_t entry = 0;
    // $gp value from the .reginfo section, when the file has one. The kernel
    // does not set $gp; the executable's own startup code does, so this is
    // informational (cross-check for the CPU thread / loader diagnostics).
    std::optional<std::uint32_t> gp;
    std::vector<LoadedSegment> segments; // PT_LOAD segments in file order
    std::uint32_t lowestAddress = 0;     // of all loaded bytes (memsz > 0)
    std::uint32_t highestAddress = 0;    // exclusive end
};

// Copies every PT_LOAD segment (zero-filling memsz beyond filesz). Validates
// the whole image before writing: on any error memory is unchanged and
// io::FormatError, std::invalid_argument or GuestMemoryFault is thrown.
// The entry point must translate to RDRAM.
LoadedElf loadElf(GuestMemory& memory, const elf::ElfFile& file);

// Convenience: open, parse and load an ELF file from disk.
LoadedElf loadElfFile(GuestMemory& memory, const std::filesystem::path& path);

} // namespace p3fes::runtime
