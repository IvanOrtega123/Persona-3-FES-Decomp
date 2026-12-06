// p3fes-extract: command-line front end of the disc extractor.
//
//   p3fes-extract inspect  <image> [--list]
//   p3fes-extract manifest <image> <out-dir> [--hash-image]
//   p3fes-extract extract  <image> <out-dir> [--hash-image] [--keep-cvm] [--no-cvm]

#include "p3fes/disc/extractor.hpp"

#include <chrono>
#include <cstdio>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

int usage()
{
    std::cerr << "usage:\n"
                 "  p3fes-extract inspect  <image> [--list]\n"
                 "  p3fes-extract manifest <image> <out-dir> [--hash-image]\n"
                 "  p3fes-extract extract  <image> <out-dir> [--hash-image] [--keep-cvm] [--no-cvm]\n"
                 "\n"
                 "The image is only read. Existing output files are never overwritten;\n"
                 "identical files are verified and kept.\n";
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    using namespace p3fes::disc;
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() < 2) {
        return usage();
    }

    ExtractOptions opts;
    const std::string command = args[0];
    opts.image = args[1];
    std::size_t next = 2;
    bool list = false;
    if (command == "inspect") {
        opts.mode = ExtractMode::Inspect;
    } else if (command == "manifest" || command == "extract") {
        if (args.size() < 3) {
            return usage();
        }
        opts.mode = command == "extract" ? ExtractMode::Full : ExtractMode::ManifestOnly;
        opts.outputDir = args[2];
        next = 3;
    } else {
        return usage();
    }
    for (; next < args.size(); ++next) {
        const std::string& a = args[next];
        if (a == "--list" && opts.mode == ExtractMode::Inspect) {
            list = true;
        } else if (a == "--hash-image" && opts.mode != ExtractMode::Inspect) {
            opts.hashImage = true;
        } else if (a == "--keep-cvm" && opts.mode == ExtractMode::Full) {
            opts.keepCvmContainers = true;
        } else if (a == "--no-cvm" && opts.mode == ExtractMode::Full) {
            opts.unpackCvm = false;
        } else {
            std::cerr << "unknown option: " << a << '\n';
            return usage();
        }
    }
    opts.log = [](const std::string& m) { std::cerr << m << '\n'; };

    const auto start = std::chrono::steady_clock::now();
    try {
        const ExtractReport report = runExtraction(opts);
        if (opts.mode != ExtractMode::Inspect) {
            writeManifests(opts, report);
        }
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

        std::cout << "serial:        " << report.serial << '\n'
                  << "region:        " << regionName(report.region) << '\n'
                  << "title:         " << (report.knownTitle.empty() ? "(not identified)" : report.knownTitle) << '\n'
                  << "boot file:     " << report.systemCnf.bootFile << " (" << report.bootElfSize << " bytes)\n"
                  << "video mode:    " << (report.systemCnf.videoMode.empty() ? "-" : report.systemCnf.videoMode) << '\n'
                  << "volume:        system '" << report.systemId << "', " << report.volumeBlocks << " blocks\n";
        for (const auto& c : report.containers) {
            std::cout << "container:     " << c.isoPath << "  " << c.fileCount << " files, "
                      << c.directoryCount << " dirs  [" << c.builder << "]\n";
        }
        std::cout << "files total:   " << report.files.size() << '\n';
        if (!report.bootElfSha256.empty()) {
            std::cout << "boot sha256:   " << report.bootElfSha256 << '\n';
        }
        if (opts.mode == ExtractMode::Full) {
            std::cout << "written:       " << report.bytesWritten << " bytes, "
                      << report.filesSkippedIdentical << " files already present and identical\n";
        }
        if (opts.mode != ExtractMode::Inspect) {
            std::cout << "manifests:     " << (opts.outputDir / "manifest").string() << '\n';
        }
        std::cout << "elapsed:       " << seconds << " s\n";
        if (list) {
            for (const auto& f : report.files) {
                std::cout << (f.container == "iso" ? "" : f.container) << f.path << '\t' << f.size << '\n';
            }
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
