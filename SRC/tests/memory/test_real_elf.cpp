// Optional check: loads the developer's own extracted main.elf into guest
// memory. Reads the path from P3FES_MAIN_ELF; exits 77 (CTest "skipped") when
// it is not set. Read-only: nothing is written to disk.

#include "p3fes/runtime/elf_loader.hpp"

#include <cstdlib>
#include <iostream>
#include <vector>

int main()
{
    using namespace p3fes::runtime;
    const char* path = std::getenv("P3FES_MAIN_ELF");
    if (path == nullptr || *path == '\0') {
        std::cout << "P3FES_MAIN_ELF not set; skipping\n";
        return 77;
    }
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::cout << (ok ? "[ PASS ] " : "[ FAIL ] ") << what << '\n';
        failures += ok ? 0 : 1;
    };
    try {
        GuestMemory m;
        const auto r = loadElfFile(m, path);
        std::cout << std::hex << "entry 0x" << r.entry << ", image 0x" << r.lowestAddress << "-0x"
                  << r.highestAddress << std::dec << ", " << r.segments.size() << " PT_LOAD segment(s)\n";
        check(translate(r.entry).region == Region::Rdram, "entry point is in RDRAM");
        check(r.lowestAddress >= 0x00100000u, "image does not overlap the kernel's first MiB");
        // Every loaded byte of each segment must equal the file bytes; compare
        // through a different view (kseg0) than the one used to load.
        const p3fes::io::FileSource src(path);
        const auto file = p3fes::elf::ElfFile::parse(src);
        bool same = true;
        for (const auto& ph : file.programs()) {
            if (ph.type != p3fes::elf::kPtLoad || ph.filesz == 0) continue;
            const auto bytes = file.segmentBytes(ph);
            std::vector<std::uint8_t> back(bytes.size());
            m.readBytes(0x80000000u | ph.vaddr, back);
            same = same && back == bytes;
        }
        check(same, "segment bytes in guest RAM equal the file (read via kseg0)");
        check(m.load32(r.entry) != 0 || m.load32(r.entry + 4) != 0, "entry point holds code words");
    } catch (const std::exception& e) {
        std::cout << "[ FAIL ] " << e.what() << '\n';
        ++failures;
    }
    return failures == 0 ? 0 : 1;
}
