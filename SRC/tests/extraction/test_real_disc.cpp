// Optional check against the developer's own disc image. It reads the image
// path from the P3FES_ISO environment variable and exits with 77 (reported by
// CTest as "skipped") when it is not set. It never writes anything.

#include "p3fes/disc/cvm.hpp"
#include "p3fes/disc/extractor.hpp"
#include "p3fes/disc/iso9660.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>

int main()
{
    using namespace p3fes::disc;
    const char* path = std::getenv("P3FES_ISO");
    if (path == nullptr || *path == '\0') {
        std::cout << "P3FES_ISO not set; skipping\n";
        return 77;
    }
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::cout << (ok ? "[ PASS ] " : "[ FAIL ] ") << what << '\n';
        failures += ok ? 0 : 1;
    };
    try {
        ExtractOptions o;
        o.image = path;
        o.mode = ExtractMode::Inspect;
        const auto r = runExtraction(o);
        check(r.systemId == "PLAYSTATION", "system identifier is PLAYSTATION");
        check(r.region != DiscRegion::Unknown, "region recognized from the boot serial");
        check(!r.knownTitle.empty(), "release is one the project has identified");
        check(r.volumeBlocks * 2048ull == r.imageSize, "volume size equals image size");
        check(!r.containers.empty(), "at least one CVM archive found");
        for (const auto& c : r.containers) {
            check(c.fileCount > 0, ("CVM has files: " + c.isoPath).c_str());
        }

        const p3fes::io::FileSource image(path);
        const auto iso = Iso9660Image::open(image);
        const auto* boot = iso.find("/" + r.systemCnf.bootFile);
        std::uint8_t head[4] = {};
        iso.readFile(*boot, 0, head);
        check(std::memcmp(head, "\x7f" "ELF", 4) == 0, "boot file starts with the ELF magic");
        std::cout << "serial " << r.serial << ", " << r.files.size() << " files\n";
    } catch (const std::exception& e) {
        std::cout << "[ FAIL ] exception: " << e.what() << '\n';
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
