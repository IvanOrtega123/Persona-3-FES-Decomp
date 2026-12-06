#include "../support/test_framework.hpp"

#include "p3fes/runtime/elf_loader.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstring>
#include <vector>

using namespace p3fes;
using namespace p3fes::runtime;

namespace {

// Records every access it sees; reads return a value derived from the address.
class RecordingDevice final : public MmioDevice {
public:
    std::vector<MmioEvent> events;
    [[nodiscard]] const char* name() const noexcept override { return "recorder"; }
    U128 read(const MmioAccess& a) override
    {
        U128 v{0x1100000000000000ull | a.paddr, 0xAABBCCDDEEFF0011ull};
        events.push_back({AccessType::Read, a, v, name()});
        return v;
    }
    void write(const MmioAccess& a, U128 v) override { events.push_back({AccessType::Write, a, v, name()}); }
};

} // namespace

// --- translation -----------------------------------------------------------

TEST_CASE("memory: kuseg RDRAM and bounds")
{
    CHECK(translate(0x00000000).region == Region::Rdram);
    CHECK_EQ(translate(0x01FFFFFF).offset, 0x01FFFFFFu);
    CHECK(translate(0x01FFFFFF).view == View::Kuseg);
    CHECK(translate(0x02000000).region == Region::Unmapped);
    CHECK(translate(0x0FFFFFFF).region == Region::Unmapped);
}

TEST_CASE("memory: kseg0 / kseg1 map physical RDRAM and hardware")
{
    auto t = translate(0x80100000);
    CHECK(t.region == Region::Rdram && t.view == View::Kseg0 && t.offset == 0x00100000u);
    t = translate(0xA0100000);
    CHECK(t.region == Region::Rdram && t.view == View::Kseg1 && t.offset == 0x00100000u);
    t = translate(0x9FFFFFFF);
    CHECK(t.region == Region::Mmio && t.offset == 0x1FFFFFFFu);
    t = translate(0xB0003000);
    CHECK(t.region == Region::Mmio && t.view == View::Kseg1 && t.offset == 0x10003000u);
    CHECK(translate(0x82000000).region == Region::Unmapped); // past RDRAM, below hardware
    CHECK(translate(0xC0000000).region == Region::Unmapped); // kseg2 not modelled
    CHECK(translate(0xFFFFFFFF).region == Region::Unmapped);
}

TEST_CASE("memory: uncached mirrors skip the kernel MiB")
{
    CHECK(translate(0x20000000).region == Region::Unmapped);
    CHECK(translate(0x200FFFFF).region == Region::Unmapped);
    auto t = translate(0x20100000);
    CHECK(t.region == Region::Rdram && t.view == View::KusegUncached && t.offset == 0x00100000u);
    t = translate(0x31FFFFF0);
    CHECK(t.region == Region::Rdram && t.view == View::KusegUncachedAccel && t.offset == 0x01FFFFF0u);
    CHECK(translate(0x300FFFFF).region == Region::Unmapped);
    CHECK(translate(0x32000000).region == Region::Unmapped);
}

TEST_CASE("memory: scratchpad window")
{
    auto t = translate(0x70000000);
    CHECK(t.region == Region::Scratchpad && t.offset == 0u);
    CHECK_EQ(translate(0x70003FFF).offset, 0x3FFFu);
    CHECK(translate(0x70004000).region == Region::Unmapped);
    CHECK(translate(0x6FFFFFFF).region == Region::Unmapped);
    // Not reachable through kseg0/kseg1 (not in physical space).
    CHECK(translate(0xF0000000).region == Region::Unmapped);
}

TEST_CASE("memory: kuseg hardware window is identity")
{
    auto t = translate(0x10000000);
    CHECK(t.region == Region::Mmio && t.view == View::KusegHardware && t.offset == 0x10000000u);
    CHECK(translate(0x1FFFFFFF).region == Region::Mmio);
}

// --- data path ---------------------------------------------------------------

TEST_CASE("memory: starts zeroed; little-endian round trip at every width")
{
    GuestMemory m;
    CHECK_EQ(m.load32(0x00100000), 0u);
    m.store32(0x00100000, 0x11223344u);
    CHECK_EQ(m.rdram()[0x100000], 0x44);
    CHECK_EQ(m.rdram()[0x100003], 0x11);
    CHECK_EQ(m.load8(0x00100000), 0x44);
    CHECK_EQ(m.load16(0x00100002), 0x1122);
    m.store64(0x00100008, 0x8877665544332211ull);
    CHECK_EQ(m.load32(0x0010000C), 0x88776655u);
    CHECK_EQ(m.load64(0x00100008), 0x8877665544332211ull);
    const U128 q{0x0706050403020100ull, 0x0F0E0D0C0B0A0908ull};
    m.store128(0x00100010, q);
    for (std::uint32_t i = 0; i < 16; ++i) CHECK_EQ(m.load8(0x00100010 + i), i);
    CHECK(m.load128(0x00100010) == q);
    m.store16(0x00100020, 0xBEEF);
    CHECK_EQ(m.load8(0x00100021), 0xBE);
    m.store8(0x00100022, 0x7F);
    CHECK_EQ(m.load32(0x00100020), 0x007FBEEFu);
}

TEST_CASE("memory: all RDRAM views alias the same bytes")
{
    GuestMemory m;
    m.store32(0x00123450, 0xCAFEBABEu);
    CHECK_EQ(m.load32(0x80123450), 0xCAFEBABEu);
    CHECK_EQ(m.load32(0xA0123450), 0xCAFEBABEu);
    CHECK_EQ(m.load32(0x20123450), 0xCAFEBABEu);
    CHECK_EQ(m.load32(0x30123450), 0xCAFEBABEu);
    m.store32(0xA0123450, 1u);
    CHECK_EQ(m.load32(0x00123450), 1u);
}

TEST_CASE("memory: scratchpad is separate from RDRAM")
{
    GuestMemory m;
    m.store64(0x70000000, 0x0123456789ABCDEFull);
    CHECK_EQ(m.scratchpad()[0], 0xEF);
    CHECK_EQ(m.load32(0x00000000), 0u);
    m.store128(0x70003FF0, U128{1, 2});
    CHECK(m.load128(0x70003FF0) == (U128{1, 2}));
}

TEST_CASE("memory: last bytes of RDRAM are accessible at every width")
{
    GuestMemory m;
    m.store128(0x01FFFFF0, U128{~0ull, ~0ull});
    CHECK_EQ(m.load8(0x01FFFFFF), 0xFF);
    CHECK_EQ(m.load64(0x81FFFFF8), ~0ull);
}

TEST_CASE("memory: misaligned accesses fault and touch nothing")
{
    GuestMemory m;
    std::uint32_t v32 = 0x5A5A5A5Au;
    CHECK(m.read32(0x00100002, &v32).fault == FaultKind::Misaligned);
    CHECK_EQ(v32, 0x5A5A5A5Au);
    std::uint16_t v16 = 0;
    CHECK(m.read16(0x00100001, &v16).fault == FaultKind::Misaligned);
    std::uint64_t v64 = 0;
    CHECK(m.read64(0x00100004, &v64).fault == FaultKind::Misaligned);
    U128 q;
    CHECK(m.read128(0x00100008, &q).fault == FaultKind::Misaligned);
    CHECK(m.write128(0x00100008, U128{1, 1}).fault == FaultKind::Misaligned);
    CHECK(m.write32(0x00100001, 0xFFFFFFFFu).fault == FaultKind::Misaligned);
    CHECK_EQ(m.load64(0x00100000), 0ull);
    CHECK_EQ(m.load64(0x00100008), 0ull);
    // Alignment is checked before translation (EE raises AdEL/AdES first).
    CHECK(m.write32(0x02000002, 0).fault == FaultKind::Misaligned);
    std::uint8_t b = 0;
    CHECK(m.read8(0x00100003, &b).ok()); // bytes are always aligned
}

TEST_CASE("memory: unmapped accesses fault; throwing wrappers report details")
{
    GuestMemory m;
    std::uint32_t v = 7;
    CHECK(m.read32(0x02000000, &v).fault == FaultKind::Unmapped);
    CHECK_EQ(v, 7u);
    CHECK(m.write8(0xC0000000, 1).fault == FaultKind::Unmapped);
    CHECK_THROWS_AS(m.load32(0x40000000), GuestMemoryFault);
    try {
        m.store16(0x20000000, 1);
        CHECK(false);
    } catch (const GuestMemoryFault& f) {
        CHECK(f.kind() == FaultKind::Unmapped);
        CHECK(f.access() == AccessType::Write);
        CHECK_EQ(f.vaddr(), 0x20000000u);
        CHECK_EQ(f.size(), 2u);
    }
    try {
        (void)m.load64(0x00000004);
        CHECK(false);
    } catch (const GuestMemoryFault& f) {
        CHECK(f.kind() == FaultKind::Misaligned);
        CHECK(f.access() == AccessType::Read);
    }
}

TEST_CASE("memory: clear zeroes RAM")
{
    GuestMemory m;
    m.store32(0x00001000, 5);
    m.store32(0x70000010, 6);
    m.clear();
    CHECK_EQ(m.load32(0x00001000), 0u);
    CHECK_EQ(m.load32(0x70000010), 0u);
}

// --- bulk and host pointers ---------------------------------------------------

TEST_CASE("memory: bulk copy, fill and host pointers")
{
    GuestMemory m;
    const std::vector<std::uint8_t> data{1, 2, 3, 4, 5};
    m.writeBytes(0x80200001, data);
    std::vector<std::uint8_t> back(5);
    m.readBytes(0x00200001, back);
    CHECK(back == data);
    m.fill(0x00200003, 2, 0xEE);
    CHECK_EQ(m.load8(0x00200004), 0xEE);
    CHECK_EQ(m.load8(0x00200005), 5); // last copied byte, past the fill
    CHECK(m.hostPointer(0x00200001, 5) == m.rdram().data() + 0x200001);
    CHECK(m.hostPointer(0x70000000, kScratchpadSize) == m.scratchpad().data());
    CHECK(m.hostPointer(0x01FFFFFF, 1) != nullptr);
}

TEST_CASE("memory: bulk ranges that leave a region are rejected without writing")
{
    GuestMemory m;
    const std::vector<std::uint8_t> two{9, 9};
    CHECK(m.hostPointer(0x01FFFFFF, 2) == nullptr);
    CHECK_THROWS_AS(m.writeBytes(0x01FFFFFF, two), GuestMemoryFault);
    CHECK_EQ(m.load8(0x01FFFFFF), 0);
    CHECK(m.hostPointer(0x70003FFF, 2) == nullptr);
    CHECK_THROWS_AS(m.fill(0x70003FFF, 2, 1), GuestMemoryFault);
    CHECK_EQ(m.scratchpad()[0x3FFF], 0);
    CHECK(m.hostPointer(0x10000000, 4) == nullptr); // MMIO is never a host pointer
    CHECK_THROWS_AS(m.writeBytes(0x12000000, two), GuestMemoryFault);
    CHECK(m.hostPointer(0xFFFFFFFF, 2) == nullptr); // 32-bit wrap
    std::vector<std::uint8_t> out(4);
    CHECK_THROWS_AS(m.readBytes(0x02000000, out), GuestMemoryFault);
    m.writeBytes(0x40000000, std::span<const std::uint8_t>{}); // empty is a no-op
}

// --- MMIO --------------------------------------------------------------------

TEST_CASE("memory: unclaimed MMIO goes to the logging stub")
{
    GuestMemory m;
    std::vector<MmioEvent> log;
    m.defaultMmio().setSink([&](const MmioEvent& e) { log.push_back(e); });
    CHECK_EQ(m.load32(0xB000F000), 0u);
    m.store32(0x1000F000, 0xDEADBEEFu);
    m.store128(0x10006000, U128{3, 4}); // e.g. a GIF FIFO quadword
    CHECK_EQ(m.defaultMmio().readCount(), 1u);
    CHECK_EQ(m.defaultMmio().writeCount(), 2u);
    CHECK_EQ(log.size(), 3u);
    CHECK(log[0].access == AccessType::Read);
    CHECK_EQ(log[0].where.paddr, 0x1000F000u);
    CHECK_EQ(log[0].where.vaddr, 0xB000F000u);
    CHECK_EQ(log[0].where.size, 4u);
    CHECK_EQ(log[1].value.lo, 0xDEADBEEFull);
    CHECK_EQ(log[2].where.size, 16u);
    CHECK(log[2].value == (U128{3, 4}));
    CHECK(std::strcmp(log[2].device, "unimplemented-mmio") == 0);
}

TEST_CASE("memory: mapped MMIO devices receive their range with sizes and values")
{
    GuestMemory m;
    auto dev = std::make_shared<RecordingDevice>();
    m.mapMmio(kPhysGsPrivBase, kPhysGsPrivSize, dev);
    CHECK(&m.mmioDeviceAt(0x12000000) == dev.get());
    CHECK(&m.mmioDeviceAt(0x12001FFF) == dev.get());
    CHECK(&m.mmioDeviceAt(0x12002000) == &m.defaultMmio());
    CHECK(&m.mmioDeviceAt(0x11FFFFFF) == &m.defaultMmio());

    m.store64(0x12001000, 0x0123456789ABCDEFull);
    CHECK_EQ(m.load8(0xB2000080), 0x80); // narrowed from the device's 128-bit result
    CHECK_EQ(m.load16(0x12000080), 0x0080);
    CHECK_EQ(m.load64(0x12000080), 0x1100000012000080ull);
    const U128 q = m.load128(0x12000090);
    CHECK_EQ(q.hi, 0xAABBCCDDEEFF0011ull);
    CHECK_EQ(dev->events.size(), 5u);
    CHECK(dev->events[0].access == AccessType::Write);
    CHECK_EQ(dev->events[0].where.size, 8u);
    CHECK_EQ(dev->events[0].value.lo, 0x0123456789ABCDEFull);
    CHECK_EQ(dev->events[0].value.hi, 0ull);
    CHECK_EQ(m.defaultMmio().readCount() + m.defaultMmio().writeCount(), 0u);

    CHECK(m.unmapMmio(kPhysGsPrivBase));
    CHECK(!m.unmapMmio(kPhysGsPrivBase));
    CHECK(&m.mmioDeviceAt(0x12000000) == &m.defaultMmio());
}

TEST_CASE("memory: MMIO mapping validation")
{
    GuestMemory m;
    auto a = std::make_shared<RecordingDevice>();
    m.mapMmio(0x10003000, 0x1000, a);
    CHECK_THROWS_AS(m.mapMmio(0x10003800, 0x1000, a), std::invalid_argument); // overlap
    CHECK_THROWS_AS(m.mapMmio(0x10002800, 0x1000, a), std::invalid_argument); // overlap from below
    CHECK_THROWS_AS(m.mapMmio(0x00100000, 0x10, a), std::invalid_argument);   // RAM, not MMIO
    CHECK_THROWS_AS(m.mapMmio(0x1FFFFFF0, 0x20, a), std::invalid_argument);   // runs past window
    CHECK_THROWS_AS(m.mapMmio(0x10000000, 0, a), std::invalid_argument);
    CHECK_THROWS_AS(m.mapMmio(0x10000000, 0x10, nullptr), std::invalid_argument);
    m.mapMmio(0x10002000, 0x1000, a); // adjacent is fine
    m.mapMmio(0x10004000, 0x1000, std::make_shared<RecordingDevice>());
    CHECK(&m.mmioDeviceAt(0x10002FFF) == a.get());
    CHECK(&m.mmioDeviceAt(0x10004000) != a.get());
}

TEST_CASE("memory: GuestMemory is movable and keeps its buffers")
{
    GuestMemory a;
    a.store32(0x100, 42);
    std::uint8_t* p = a.rdram().data();
    GuestMemory b(std::move(a));
    CHECK(b.rdram().data() == p);
    CHECK_EQ(b.load32(0x100), 42u);
}

// --- segment / ELF loading -------------------------------------------------------

TEST_CASE("memory: loadSegments copies and zero-fills")
{
    GuestMemory m;
    m.fill(0x00100000, 0x40, 0xCC);
    const std::vector<std::uint8_t> bytes{1, 2, 3, 4};
    const SegmentImage segs[] = {{0x00100000, bytes, 0x20}, {0x70000000, {}, 0x10}};
    loadSegments(m, segs);
    CHECK_EQ(m.load32(0x00100000), 0x04030201u);
    CHECK_EQ(m.load32(0x00100004), 0u);
    CHECK_EQ(m.load32(0x0010001C), 0u);
    CHECK_EQ(m.load8(0x00100020), 0xCC); // past memsz untouched
}

TEST_CASE("memory: loadSegments validates everything before writing")
{
    GuestMemory m;
    const std::vector<std::uint8_t> bytes{1, 2, 3, 4};
    const SegmentImage bad[] = {{0x00100000, bytes, 4}, {0x01FFFFFE, bytes, 4}};
    CHECK_THROWS_AS(loadSegments(m, bad), GuestMemoryFault);
    CHECK_EQ(m.load32(0x00100000), 0u); // first segment not written either
    const SegmentImage tooBig[] = {{0x00100000, bytes, 2}};
    CHECK_THROWS_AS(loadSegments(m, tooBig), std::invalid_argument);
    const SegmentImage wraps[] = {{0xFFFFFFF0, bytes, 0x20}};
    CHECK_THROWS_AS(loadSegments(m, wraps), std::invalid_argument);
    const SegmentImage mmio[] = {{0x10000000, bytes, 4}};
    CHECK_THROWS_AS(loadSegments(m, mmio), GuestMemoryFault);
}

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

struct Seg {
    std::uint32_t vaddr, filesz, memsz;
};

// Minimal ELF32 LE MIPS executable: program headers only, no sections.
std::vector<std::uint8_t> makeElf(std::uint32_t entry, const std::vector<Seg>& segs)
{
    const std::size_t phoff = 52;
    std::size_t dataOff = phoff + 32 * segs.size();
    std::size_t total = dataOff;
    for (const auto& s : segs) total += s.filesz;
    std::vector<std::uint8_t> b(total, 0);
    std::memcpy(b.data(), "\x7f" "ELF\x01\x01\x01", 7);
    put16(b, 16, 2);
    put16(b, 18, 8);
    put32(b, 20, 1);
    put32(b, 24, entry);
    put32(b, 28, static_cast<std::uint32_t>(phoff));
    put16(b, 40, 52);
    put16(b, 42, 32);
    put16(b, 44, static_cast<std::uint16_t>(segs.size()));
    put16(b, 46, 40);
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const std::size_t at = phoff + 32 * i;
        put32(b, at, 1);
        put32(b, at + 4, static_cast<std::uint32_t>(dataOff));
        put32(b, at + 8, segs[i].vaddr);
        put32(b, at + 12, segs[i].vaddr);
        put32(b, at + 16, segs[i].filesz);
        put32(b, at + 20, segs[i].memsz);
        put32(b, at + 24, 7);
        put32(b, at + 28, 0x10);
        for (std::uint32_t k = 0; k < segs[i].filesz; ++k) b[dataOff + k] = static_cast<std::uint8_t>(0x10 + i + k);
        dataOff += segs[i].filesz;
    }
    return b;
}

} // namespace

TEST_CASE("memory: loadElf loads PT_LOAD segments and reports layout")
{
    GuestMemory m;
    const io::MemorySource src(makeElf(0x00100008, {{0x00100000, 0x10, 0x40}, {0x00200000, 0, 0x20}}));
    const auto file = elf::ElfFile::parse(src);
    m.fill(0x00200000, 0x20, 0xAB);
    const auto r = loadElf(m, file);
    CHECK_EQ(r.entry, 0x00100008u);
    CHECK(!r.gp.has_value());
    CHECK_EQ(r.segments.size(), 2u);
    CHECK_EQ(r.segments[0].memsz, 0x40u);
    CHECK_EQ(r.lowestAddress, 0x00100000u);
    CHECK_EQ(r.highestAddress, 0x00200020u);
    CHECK_EQ(m.load8(0x00100000), 0x10);
    CHECK_EQ(m.load8(0x0010000F), 0x1F);
    CHECK_EQ(m.load32(0x00100010), 0u);
    CHECK_EQ(m.load32(0x0020001C), 0u); // bss cleared
}

TEST_CASE("memory: loadElf rejects images that do not fit guest RAM")
{
    GuestMemory m;
    {
        const io::MemorySource src(makeElf(0x00100000, {{0x00100000, 4, 4}, {0x01FFFFF0, 0, 0x20}}));
        const auto file = elf::ElfFile::parse(src);
        CHECK_THROWS_AS(loadElf(m, file), GuestMemoryFault);
        CHECK_EQ(m.load32(0x00100000), 0u);
    }
    {
        const io::MemorySource src(makeElf(0x02000000, {{0x00100000, 4, 4}}));
        const auto file = elf::ElfFile::parse(src);
        CHECK_THROWS_AS(loadElf(m, file), io::FormatError); // entry outside RDRAM
        CHECK_EQ(m.load32(0x00100000), 0u);
    }
}
