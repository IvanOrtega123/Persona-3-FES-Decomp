#include "p3fes/runtime/guest_memory.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <sstream>
#include <type_traits>

namespace p3fes::runtime {

static_assert(std::endian::native == std::endian::little,
              "GuestMemory stores guest data in host byte order; a big-endian host needs byte swapping");
static_assert(sizeof(U128) == 16);

namespace {

// Mirror windows modelled after ps2tek's EE memory map (docs/guest-memory.md):
// the uncached and uncached-accelerated views start 1 MiB in (the first MiB is
// the kernel's) and run to the end of RDRAM.
constexpr std::uint32_t kUncachedBase = 0x20000000u;
constexpr std::uint32_t kAccelBase = 0x30000000u;
constexpr std::uint32_t kMirrorSkip = 0x00100000u;

const char* faultName(FaultKind k)
{
    switch (k) {
    case FaultKind::None: return "none";
    case FaultKind::Misaligned: return "misaligned";
    case FaultKind::Unmapped: return "unmapped";
    case FaultKind::CrossesEnd: return "crosses region end";
    }
    return "?";
}

std::string faultMessage(FaultKind kind, AccessType access, std::uint32_t vaddr, std::uint32_t size)
{
    std::ostringstream s;
    s << "guest memory fault: " << faultName(kind) << ' ' << (access == AccessType::Read ? "read" : "write")
      << " of " << size << " byte(s) at 0x" << std::hex << vaddr;
    return s.str();
}

template <typename T>
U128 toU128(const T& v)
{
    if constexpr (std::is_same_v<T, U128>) {
        return v;
    } else {
        return U128{static_cast<std::uint64_t>(v), 0};
    }
}

template <typename T>
T fromU128(const U128& v)
{
    if constexpr (std::is_same_v<T, U128>) {
        return v;
    } else {
        return static_cast<T>(v.lo);
    }
}

} // namespace

// ---------------------------------------------------------------------------

Translation translate(std::uint32_t vaddr) noexcept
{
    if (vaddr >= 0x80000000u && vaddr < 0xC0000000u) {
        const std::uint32_t phys = vaddr & 0x1FFFFFFFu;
        const View view = vaddr < 0xA0000000u ? View::Kseg0 : View::Kseg1;
        if (phys < kRdramSize) {
            return {Region::Rdram, view, phys};
        }
        if (phys >= kPhysMmioBase) { // phys < kPhysMmioEnd by construction
            return {Region::Mmio, view, phys};
        }
        return {};
    }
    if (vaddr < kRdramSize) {
        return {Region::Rdram, View::Kuseg, vaddr};
    }
    if (vaddr >= kPhysMmioBase && vaddr < kPhysMmioEnd) {
        return {Region::Mmio, View::KusegHardware, vaddr};
    }
    if (vaddr >= kUncachedBase + kMirrorSkip && vaddr < kUncachedBase + kRdramSize) {
        return {Region::Rdram, View::KusegUncached, vaddr - kUncachedBase};
    }
    if (vaddr >= kAccelBase + kMirrorSkip && vaddr < kAccelBase + kRdramSize) {
        return {Region::Rdram, View::KusegUncachedAccel, vaddr - kAccelBase};
    }
    if (vaddr >= kScratchpadBase && vaddr - kScratchpadBase < kScratchpadSize) {
        return {Region::Scratchpad, View::KusegScratchpad, vaddr - kScratchpadBase};
    }
    return {};
}

GuestMemoryFault::GuestMemoryFault(FaultKind kind, AccessType access, std::uint32_t vaddr, std::uint32_t size)
    : std::runtime_error(faultMessage(kind, access, vaddr, size)), kind_(kind), access_(access), vaddr_(vaddr),
      size_(size)
{
}

// ---------------------------------------------------------------------------

U128 LoggingMmioStub::read(const MmioAccess& access)
{
    ++reads_;
    if (sink_) {
        sink_(MmioEvent{AccessType::Read, access, U128{}, name_.c_str()});
    }
    return U128{};
}

void LoggingMmioStub::write(const MmioAccess& access, U128 value)
{
    ++writes_;
    if (sink_) {
        sink_(MmioEvent{AccessType::Write, access, value, name_.c_str()});
    }
}

// ---------------------------------------------------------------------------

GuestMemory::GuestMemory()
    : rdram_(std::make_unique<std::uint8_t[]>(kRdramSize)),
      scratchpad_(std::make_unique<std::uint8_t[]>(kScratchpadSize)),
      defaultMmio_(std::make_shared<LoggingMmioStub>())
{
    // make_unique<T[]> value-initializes: both arrays start zeroed.
}

GuestMemory::~GuestMemory() = default;
GuestMemory::GuestMemory(GuestMemory&&) noexcept = default;
GuestMemory& GuestMemory::operator=(GuestMemory&&) noexcept = default;

void GuestMemory::clear() noexcept
{
    std::memset(rdram_.get(), 0, kRdramSize);
    std::memset(scratchpad_.get(), 0, kScratchpadSize);
}

std::uint8_t* GuestMemory::ramRange(std::uint32_t vaddr, std::uint32_t size) noexcept
{
    const Translation t = translate(vaddr);
    std::uint8_t* base = nullptr;
    std::uint32_t limit = 0;
    if (t.region == Region::Rdram) {
        base = rdram_.get();
        limit = kRdramSize;
    } else if (t.region == Region::Scratchpad) {
        base = scratchpad_.get();
        limit = kScratchpadSize;
    } else {
        return nullptr;
    }
    if (size > limit || t.offset > limit - size) {
        return nullptr;
    }
    // The range must also be contiguous in virtual space: the end must
    // translate into the same region at the matching offset.
    if (size > 0) {
        const std::uint64_t lastV = static_cast<std::uint64_t>(vaddr) + size - 1;
        if (lastV > 0xFFFFFFFFull) {
            return nullptr;
        }
        const Translation e = translate(static_cast<std::uint32_t>(lastV));
        if (e.region != t.region || e.offset != t.offset + size - 1) {
            return nullptr;
        }
    }
    return base + t.offset;
}

std::uint8_t* GuestMemory::hostPointer(std::uint32_t vaddr, std::uint32_t size) noexcept
{
    return ramRange(vaddr, size);
}

template <typename T>
AccessResult GuestMemory::readT(std::uint32_t vaddr, T* out)
{
    constexpr std::uint32_t n = sizeof(T);
    if ((vaddr & (n - 1)) != 0) {
        return {FaultKind::Misaligned};
    }
    const Translation t = translate(vaddr);
    switch (t.region) {
    case Region::Rdram:
        std::memcpy(out, rdram_.get() + t.offset, n); // aligned => never crosses the end
        return {};
    case Region::Scratchpad:
        std::memcpy(out, scratchpad_.get() + t.offset, n);
        return {};
    case Region::Mmio: {
        const MmioAccess a{t.offset, vaddr, static_cast<std::uint8_t>(n)};
        *out = fromU128<T>(mmioDeviceAt(t.offset).read(a));
        return {};
    }
    case Region::Unmapped: break;
    }
    return {FaultKind::Unmapped};
}

template <typename T>
AccessResult GuestMemory::writeT(std::uint32_t vaddr, const T& value)
{
    constexpr std::uint32_t n = sizeof(T);
    if ((vaddr & (n - 1)) != 0) {
        return {FaultKind::Misaligned};
    }
    const Translation t = translate(vaddr);
    switch (t.region) {
    case Region::Rdram:
        std::memcpy(rdram_.get() + t.offset, &value, n);
        return {};
    case Region::Scratchpad:
        std::memcpy(scratchpad_.get() + t.offset, &value, n);
        return {};
    case Region::Mmio: {
        const MmioAccess a{t.offset, vaddr, static_cast<std::uint8_t>(n)};
        mmioDeviceAt(t.offset).write(a, toU128(value));
        return {};
    }
    case Region::Unmapped: break;
    }
    return {FaultKind::Unmapped};
}

AccessResult GuestMemory::read8(std::uint32_t v, std::uint8_t* o) { return readT(v, o); }
AccessResult GuestMemory::read16(std::uint32_t v, std::uint16_t* o) { return readT(v, o); }
AccessResult GuestMemory::read32(std::uint32_t v, std::uint32_t* o) { return readT(v, o); }
AccessResult GuestMemory::read64(std::uint32_t v, std::uint64_t* o) { return readT(v, o); }
AccessResult GuestMemory::read128(std::uint32_t v, U128* o) { return readT(v, o); }
AccessResult GuestMemory::write8(std::uint32_t v, std::uint8_t x) { return writeT(v, x); }
AccessResult GuestMemory::write16(std::uint32_t v, std::uint16_t x) { return writeT(v, x); }
AccessResult GuestMemory::write32(std::uint32_t v, std::uint32_t x) { return writeT(v, x); }
AccessResult GuestMemory::write64(std::uint32_t v, std::uint64_t x) { return writeT(v, x); }
AccessResult GuestMemory::write128(std::uint32_t v, U128 x) { return writeT(v, x); }

namespace {
template <typename T, typename F>
T loadOrThrow(F&& f, std::uint32_t vaddr)
{
    T v{};
    const AccessResult r = f(vaddr, &v);
    if (!r.ok()) {
        throw GuestMemoryFault(r.fault, AccessType::Read, vaddr, sizeof(T));
    }
    return v;
}
void throwIf(AccessResult r, std::uint32_t vaddr, std::uint32_t size)
{
    if (!r.ok()) {
        throw GuestMemoryFault(r.fault, AccessType::Write, vaddr, size);
    }
}
} // namespace

std::uint8_t GuestMemory::load8(std::uint32_t v)
{
    return loadOrThrow<std::uint8_t>([this](std::uint32_t a, std::uint8_t* o) { return read8(a, o); }, v);
}
std::uint16_t GuestMemory::load16(std::uint32_t v)
{
    return loadOrThrow<std::uint16_t>([this](std::uint32_t a, std::uint16_t* o) { return read16(a, o); }, v);
}
std::uint32_t GuestMemory::load32(std::uint32_t v)
{
    return loadOrThrow<std::uint32_t>([this](std::uint32_t a, std::uint32_t* o) { return read32(a, o); }, v);
}
std::uint64_t GuestMemory::load64(std::uint32_t v)
{
    return loadOrThrow<std::uint64_t>([this](std::uint32_t a, std::uint64_t* o) { return read64(a, o); }, v);
}
U128 GuestMemory::load128(std::uint32_t v)
{
    return loadOrThrow<U128>([this](std::uint32_t a, U128* o) { return read128(a, o); }, v);
}
void GuestMemory::store8(std::uint32_t v, std::uint8_t x) { throwIf(write8(v, x), v, 1); }
void GuestMemory::store16(std::uint32_t v, std::uint16_t x) { throwIf(write16(v, x), v, 2); }
void GuestMemory::store32(std::uint32_t v, std::uint32_t x) { throwIf(write32(v, x), v, 4); }
void GuestMemory::store64(std::uint32_t v, std::uint64_t x) { throwIf(write64(v, x), v, 8); }
void GuestMemory::store128(std::uint32_t v, U128 x) { throwIf(write128(v, x), v, 16); }

// ---------------------------------------------------------------------------

namespace {
std::uint32_t checkedLength(std::size_t n, AccessType access, std::uint32_t vaddr)
{
    if (n > 0xFFFFFFFFull) {
        throw GuestMemoryFault(FaultKind::CrossesEnd, access, vaddr, 0xFFFFFFFFu);
    }
    return static_cast<std::uint32_t>(n);
}
} // namespace

void GuestMemory::writeBytes(std::uint32_t vaddr, std::span<const std::uint8_t> src)
{
    const std::uint32_t n = checkedLength(src.size(), AccessType::Write, vaddr);
    if (n == 0) {
        return;
    }
    std::uint8_t* p = ramRange(vaddr, n);
    if (p == nullptr) {
        throw GuestMemoryFault(translate(vaddr).region == Region::Unmapped ? FaultKind::Unmapped
                                                                           : FaultKind::CrossesEnd,
                               AccessType::Write, vaddr, n);
    }
    std::memcpy(p, src.data(), n);
}

void GuestMemory::readBytes(std::uint32_t vaddr, std::span<std::uint8_t> dst)
{
    const std::uint32_t n = checkedLength(dst.size(), AccessType::Read, vaddr);
    if (n == 0) {
        return;
    }
    const std::uint8_t* p = ramRange(vaddr, n);
    if (p == nullptr) {
        throw GuestMemoryFault(translate(vaddr).region == Region::Unmapped ? FaultKind::Unmapped
                                                                           : FaultKind::CrossesEnd,
                               AccessType::Read, vaddr, n);
    }
    std::memcpy(dst.data(), p, n);
}

void GuestMemory::fill(std::uint32_t vaddr, std::uint32_t length, std::uint8_t value)
{
    if (length == 0) {
        return;
    }
    std::uint8_t* p = ramRange(vaddr, length);
    if (p == nullptr) {
        throw GuestMemoryFault(translate(vaddr).region == Region::Unmapped ? FaultKind::Unmapped
                                                                           : FaultKind::CrossesEnd,
                               AccessType::Write, vaddr, length);
    }
    std::memset(p, value, length);
}

// ---------------------------------------------------------------------------

void GuestMemory::mapMmio(std::uint32_t paddr, std::uint32_t length, std::shared_ptr<MmioDevice> device)
{
    if (!device) {
        throw std::invalid_argument("mapMmio: null device");
    }
    if (length == 0 || paddr < kPhysMmioBase || paddr >= kPhysMmioEnd || length > kPhysMmioEnd - paddr) {
        throw std::invalid_argument("mapMmio: range outside the MMIO window");
    }
    const std::uint32_t end = paddr + length;
    for (const auto& m : mmio_) {
        if (paddr < m.end && m.base < end) {
            throw std::invalid_argument(std::string("mapMmio: range overlaps device ") + m.device->name());
        }
    }
    const auto pos = std::lower_bound(mmio_.begin(), mmio_.end(), paddr,
                                      [](const MmioMapping& m, std::uint32_t a) { return m.base < a; });
    mmio_.insert(pos, MmioMapping{paddr, end, std::move(device)});
}

bool GuestMemory::unmapMmio(std::uint32_t paddr)
{
    const auto it = std::find_if(mmio_.begin(), mmio_.end(), [paddr](const MmioMapping& m) { return m.base == paddr; });
    if (it == mmio_.end()) {
        return false;
    }
    mmio_.erase(it);
    return true;
}

MmioDevice& GuestMemory::mmioDeviceAt(std::uint32_t paddr) noexcept
{
    // upper_bound on base, then step back: the candidate mapping with base <= paddr.
    auto it = std::upper_bound(mmio_.begin(), mmio_.end(), paddr,
                               [](std::uint32_t a, const MmioMapping& m) { return a < m.base; });
    if (it != mmio_.begin()) {
        --it;
        if (paddr < it->end) {
            return *it->device;
        }
    }
    return *defaultMmio_;
}

// ---------------------------------------------------------------------------

void loadSegments(GuestMemory& memory, std::span<const SegmentImage> segments)
{
    // Validate everything first so a bad segment leaves memory untouched.
    for (const auto& s : segments) {
        if (s.bytes.size() > s.memsz) {
            throw std::invalid_argument("loadSegments: segment file size exceeds its memory size");
        }
        if (s.memsz == 0) {
            continue;
        }
        if (static_cast<std::uint64_t>(s.vaddr) + s.memsz > 0x100000000ull) {
            throw std::invalid_argument("loadSegments: segment wraps the 32-bit address space");
        }
        if (memory.hostPointer(s.vaddr, s.memsz) == nullptr) {
            throw GuestMemoryFault(translate(s.vaddr).region == Region::Unmapped ? FaultKind::Unmapped
                                                                                 : FaultKind::CrossesEnd,
                                   AccessType::Write, s.vaddr, s.memsz);
        }
    }
    for (const auto& s : segments) {
        if (s.memsz == 0) {
            continue;
        }
        const auto filesz = static_cast<std::uint32_t>(s.bytes.size());
        memory.writeBytes(s.vaddr, s.bytes);
        memory.fill(s.vaddr + filesz, s.memsz - filesz, 0);
    }
}

} // namespace p3fes::runtime
