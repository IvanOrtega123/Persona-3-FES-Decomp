#include "../support/test_framework.hpp"

#include "p3fes/elf/elf32.hpp"

#include <cstring>

using namespace p3fes;
using io::FormatError;
using io::MemorySource;

namespace {

void put16(std::vector<std::uint8_t>& b, std::size_t at, std::uint16_t v)
{
    b[at] = static_cast<std::uint8_t>(v);
    b[at + 1] = static_cast<std::uint8_t>(v >> 8);
}
void put32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) b[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
}

// ELF with one PT_LOAD (0x100 bytes at vaddr 0x100000, memsz 0x200) and
// sections: null, main, .comment, .reginfo, .shstrtab.
std::vector<std::uint8_t> makeElf()
{
    const char shstr[] = "\0main\0.comment\0.reginfo\0.shstrtab\0";
    const std::size_t shstrSize = sizeof shstr; // includes final NUL
    const std::size_t codeOff = 0x80, commentOff = 0x180, reginfoOff = 0x1A0, shstrOff = 0x1C0, shOff = 0x200;
    std::vector<std::uint8_t> b(shOff + 5 * 40, 0);
    std::memcpy(b.data(), "\x7f" "ELF\x01\x01\x01", 7);
    put16(b, 16, 2);
    put16(b, 18, 8);
    put32(b, 20, 1);
    put32(b, 24, 0x100008);
    put32(b, 28, 52);
    put32(b, 32, static_cast<std::uint32_t>(shOff));
    put16(b, 40, 52);
    put16(b, 42, 32);
    put16(b, 44, 1);
    put16(b, 46, 40);
    put16(b, 48, 5);
    put16(b, 50, 4);
    // PT_LOAD
    put32(b, 52, 1);
    put32(b, 56, static_cast<std::uint32_t>(codeOff));
    put32(b, 60, 0x100000);
    put32(b, 64, 0x100000);
    put32(b, 68, 0x100);
    put32(b, 72, 0x200);
    put32(b, 76, 7);
    put32(b, 80, 0x80);
    for (std::size_t i = 0; i < 0x100; ++i) b[codeOff + i] = static_cast<std::uint8_t>(i);
    std::memcpy(&b[commentOff], "MW TEST\0PlayStation2\0", 21);
    put32(b, reginfoOff, 0xF7FFFFFE);
    put32(b, reginfoOff + 20, 0x7D4FF0);
    std::memcpy(&b[shstrOff], shstr, shstrSize);
    auto sec = [&](int i, std::uint32_t name, std::uint32_t type, std::uint32_t addr, std::size_t off, std::size_t size) {
        const std::size_t at = shOff + static_cast<std::size_t>(i) * 40;
        put32(b, at, name);
        put32(b, at + 4, type);
        put32(b, at + 12, addr);
        put32(b, at + 16, static_cast<std::uint32_t>(off));
        put32(b, at + 20, static_cast<std::uint32_t>(size));
    };
    sec(1, 1, 1, 0x100000, codeOff, 0x100);
    sec(2, 6, 1, 0, commentOff, 21);
    sec(3, 15, 0x70000006, 0, reginfoOff, 24);
    sec(4, 24, 3, 0, shstrOff, shstrSize);
    return b;
}

} // namespace

TEST_CASE("elf32: parses headers, sections, .comment and .reginfo")
{
    const MemorySource src(makeElf());
    const auto e = elf::ElfFile::parse(src);
    CHECK_EQ(e.header().entry, 0x100008u);
    CHECK_EQ(e.programs().size(), 1u);
    CHECK_EQ(e.sections().size(), 5u);
    CHECK_EQ(e.sections()[1].name, "main");
    CHECK_EQ(e.sections()[4].name, ".shstrtab");
    CHECK(e.regInfo().has_value());
    CHECK_EQ(e.regInfo()->gpValue, 0x7D4FF0u);
    CHECK_EQ(e.comments().size(), 2u);
    CHECK_EQ(e.comments()[0], "MW TEST");
    CHECK(!e.hasSymbolTable());

    std::uint32_t base = 0;
    const auto img = e.loadImage(&base);
    CHECK_EQ(base, 0x100000u);
    CHECK_EQ(img.size(), 0x200u);
    CHECK_EQ(img[0xFF], 0xFF);
    CHECK_EQ(img[0x100], 0); // memsz-only part is zero-filled
}

TEST_CASE("elf32: rejects malformed headers")
{
    {
        auto b = makeElf();
        b[0] = 0;
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        b[4] = 2; // ELFCLASS64
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        put16(b, 18, 3); // x86
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        put32(b, 68, 0x10000); // filesz past the end of the file
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        put32(b, 68, 0x300); // filesz > memsz, still inside the file
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        put16(b, 48, 0x7FFF); // section count past the end
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        put16(b, 50, 9); // shstrndx out of range
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        auto b = makeElf();
        put32(b, 0x200 + 40 * 1, 0x7000); // section name offset out of range
        const MemorySource src(b);
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
    {
        const MemorySource src(std::vector<std::uint8_t>(20, 0));
        CHECK_THROWS_AS(elf::ElfFile::parse(src), FormatError);
    }
}

TEST_CASE("elf32: xor word crc")
{
    const MemorySource src(std::vector<std::uint8_t>{1, 0, 0, 0, 2, 0, 0, 0, 0xFF});
    CHECK_EQ(elf::xorWordCrc(src), 3u);
}
