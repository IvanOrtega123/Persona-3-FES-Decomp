// p3fes-elf: writes validated header metadata of a PS2 ELF as JSON.
//
//   p3fes-elf info <elf> [<out.json>]
//
// Without <out.json> the JSON goes to stdout. The ELF is only read.

#include "p3fes/crypto/sha256.hpp"
#include "p3fes/elf/elf32.hpp"
#include "p3fes/json/json_writer.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace {

std::string hex32(std::uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08x", v);
    return buf;
}

void writeInfo(std::ostream& out, const std::filesystem::path& path)
{
    using namespace p3fes;
    const io::FileSource src(path);
    const auto elf = elf::ElfFile::parse(src);
    crypto::Sha256 sha;
    {
        std::vector<std::uint8_t> buf(1u << 20);
        for (std::uint64_t off = 0; off < src.size();) {
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), src.size() - off));
            src.read(off, std::span<std::uint8_t>(buf.data(), n));
            sha.update(std::span<const std::uint8_t>(buf.data(), n));
            off += n;
        }
    }

    json::JsonWriter w(out);
    const auto& h = elf.header();
    w.beginObject();
    w.key("schema").value("p3fes.elf/1");
    w.key("file_name").value(path.filename().string());
    w.key("size").value(src.size());
    w.key("sha256").value(crypto::Sha256::toHex(sha.finish()));
    w.key("xor_word_crc").value(hex32(elf::xorWordCrc(src)));
    w.key("type").value(static_cast<std::uint32_t>(h.type));
    w.key("machine").value(static_cast<std::uint32_t>(h.machine));
    w.key("entry").value(hex32(h.entry));
    w.key("flags").value(hex32(h.flags));
    w.key("has_symbol_table").value(elf.hasSymbolTable());
    w.key("program_headers").beginArray();
    for (const auto& p : elf.programs()) {
        w.beginObject();
        w.key("type").value(hex32(p.type));
        w.key("offset").value(hex32(p.offset));
        w.key("vaddr").value(hex32(p.vaddr));
        w.key("filesz").value(hex32(p.filesz));
        w.key("memsz").value(hex32(p.memsz));
        w.key("flags").value(p.flags);
        w.key("align").value(hex32(p.align));
        w.endObject();
    }
    w.endArray();
    w.key("sections").beginArray();
    for (const auto& s : elf.sections()) {
        w.beginObject();
        w.key("name").value(s.name);
        w.key("type").value(hex32(s.type));
        w.key("flags").value(hex32(s.flags));
        w.key("addr").value(hex32(s.addr));
        w.key("offset").value(hex32(s.offset));
        w.key("size").value(hex32(s.size));
        w.key("link").value(s.link);
        w.key("info").value(s.info);
        w.key("align").value(s.addralign);
        w.key("entsize").value(s.entsize);
        w.endObject();
    }
    w.endArray();
    w.key("reginfo");
    if (elf.regInfo()) {
        const auto& r = *elf.regInfo();
        w.beginObject();
        w.key("gpr_mask").value(hex32(r.gprMask));
        w.key("cpr_mask").beginArray();
        for (const auto m : r.cprMask) w.value(hex32(m));
        w.endArray();
        w.key("gp").value(hex32(r.gpValue));
        w.endObject();
    } else {
        w.null();
    }
    w.key("comments").beginArray();
    for (const auto& c : elf.comments()) w.value(c);
    w.endArray();
    w.endObject();
    w.finish();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3 || std::string(argv[1]) != "info") {
        std::cerr << "usage: p3fes-elf info <elf> [<out.json>]\n";
        return 2;
    }
    try {
        if (argc >= 4) {
            const std::filesystem::path outPath = argv[3];
            if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path());
            std::ostringstream buf;
            writeInfo(buf, argv[2]);
            std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
            out << buf.str();
            if (!out) throw std::runtime_error("cannot write " + outPath.string());
        } else {
            writeInfo(std::cout, argv[2]);
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
